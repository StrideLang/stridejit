#include "gtest/gtest.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <map>
#include <string>
#include <vector>

#include "stride/stridejit/strideenvironment.hpp"
#include "llvm/Support/raw_ostream.h"

namespace {

TEST(JITDomainTest, PassThru) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "passthru.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("TestDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 1, std::nullopt, "TestDomain");
  strenv.invoke("TestDomain_process", args);
  double out = strenv
                   .getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                         "TestDomain")
                   .value_or(0);

  EXPECT_FLOAT_EQ(out, 1.0);
}

TEST(JITDomainTest, DomainNameIsSubstringOfAnother) {
  // State struct lookup order depends on node addresses, so a substring match
  // only failed some of the time. Repeat with fresh environments to catch it.
  for (int i = 0; i < 10; ++i) {
    strd::StrideEnvironment strenv;
    auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                 "domain_name_prefix.stride");
    ASSERT_TRUE(ret);
    ret = strenv.compileInMemory();
    ASSERT_TRUE(ret);

    const auto *info = strenv.mStrideEnv.getStateStructInfo("PipelineDomain");
    ASSERT_NE(info, nullptr);
    ASSERT_NE(info->structType, nullptr);
    EXPECT_EQ(info->structType->getName().str(),
              "struct.PipelineDomain_state");

    auto statePtr = strenv.allocateSharedState("PipelineDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    ASSERT_TRUE(strenv.setStateVar(statePtr.get(), "PipeIn", 2.0,
                                   std::nullopt, "PipelineDomain"));
    strenv.invoke("PipelineDomain_process", args);
    auto out = strenv.getStateVar<double>(statePtr.get(), "PipeOut",
                                          std::nullopt, "PipelineDomain");
    ASSERT_TRUE(out.has_value());
    EXPECT_DOUBLE_EQ(*out, 12.0);
  }
}

TEST(JITDomainTest, DomainVariable) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_variable.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("TestDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 6, std::nullopt, "TestDomain");
  strenv.invoke("TestDomain_process", args);

  auto A = strenv.getStateVar<int32_t>(statePtr.get(), "A", std::nullopt,
                                       "TestDomain");
  EXPECT_TRUE(A.has_value());
  EXPECT_EQ(*A, 6);
}

TEST(JITDomainTest, BlockDefaults) {
  // Test defaults for signal declaration of domain variable
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "block_default.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("TestDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.invoke("TestDomain_init", args);
  strenv.invoke("TestDomain_process", args);

  auto out = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                         "TestDomain");
  EXPECT_TRUE(out.has_value());
  EXPECT_EQ(out.value_or(0), 6);
}

TEST(JITDomainTest, DomainInit) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_init.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.invoke("RootDomain_init", args);
  auto In = strenv.getStateVar<int32_t>(statePtr.get(), "In", std::nullopt,
                                        "RootDomain");
  auto In2 = strenv.getStateVar<int32_t>(statePtr.get(), "In2", std::nullopt,
                                         "RootDomain");
  EXPECT_EQ(In.value_or(0), 3);
  EXPECT_EQ(In2.value_or(0), 10);

  strenv.invoke("RootDomain_process", args);
  In = strenv.getStateVar<int32_t>(statePtr.get(), "In", std::nullopt,
                                   "RootDomain");
  In2 = strenv.getStateVar<int32_t>(statePtr.get(), "In2", std::nullopt,
                                    "RootDomain");
  EXPECT_EQ(In.value_or(0), 5);
  EXPECT_EQ(In2.value_or(0), 11);

  strenv.invoke("RootDomain_init", args);
  In = strenv.getStateVar<int32_t>(statePtr.get(), "In", std::nullopt,
                                   "RootDomain");
  In2 = strenv.getStateVar<int32_t>(statePtr.get(), "In2", std::nullopt,
                                    "RootDomain");
  EXPECT_EQ(In.value_or(0), 3);
  EXPECT_EQ(In2.value_or(0), 10);
}

TEST(JITDomainTest, DomainFunctions) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "module.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  EXPECT_EQ(strenv.mStrideEnv.domainArgs.size(), 1);
  EXPECT_EQ(strenv.mStrideEnv.domainArgs["RootDomain"].size(), 1);
  EXPECT_EQ(strenv.mStrideEnv.domainArgs["RootDomain"][0].name, "Out");
  EXPECT_EQ(strenv.mStrideEnv.domainArgs["RootDomain"][0].type,
            strd::DataType::DOUBLE);
}

TEST(JITDomainTest, MultipleDomains) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domains.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("TestDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 1.0, std::nullopt, "TestDomain");
  strenv.invoke("TestDomain_process", args);
  auto out = strenv
                 .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                      "TestDomain")
                 .value_or(0.0);
  EXPECT_EQ(out, 1);
}

TEST(JITDomainTest, SignalReset) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "reset.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.invoke("RootDomain_init", args);

  strenv.invoke("RootDomain_process", args);
  auto In =
      strenv
          .getStateVar<double>(statePtr.get(), "In", std::nullopt, "RootDomain")
          .value_or(0.0);
  EXPECT_EQ(In, 5.0);

  strenv.invoke("RootDomain_process", args);
  In =
      strenv
          .getStateVar<double>(statePtr.get(), "In", std::nullopt, "RootDomain")
          .value_or(0.0);
  EXPECT_EQ(In, 7.0);

  strenv.invoke("RootDomain_process", args);
  In =
      strenv
          .getStateVar<double>(statePtr.get(), "In", std::nullopt, "RootDomain")
          .value_or(0.0);
  EXPECT_EQ(In, 9.0);

  strenv.invoke("RootDomain_process", args);
  In =
      strenv
          .getStateVar<double>(statePtr.get(), "In", std::nullopt, "RootDomain")
          .value_or(0.0);
  EXPECT_EQ(In, 11.0);

  strenv.invoke("RootDomain_process", args);
  In =
      strenv
          .getStateVar<double>(statePtr.get(), "In", std::nullopt, "RootDomain")
          .value_or(0.0);
  EXPECT_EQ(In, 13.0);

  strenv.invoke("RootDomain_process", args);
  In =
      strenv
          .getStateVar<double>(statePtr.get(), "In", std::nullopt, "RootDomain")
          .value_or(0.0);
  EXPECT_EQ(In, 5.0);

  strenv.invoke("RootDomain_process", args);
  In =
      strenv
          .getStateVar<double>(statePtr.get(), "In", std::nullopt, "RootDomain")
          .value_or(0.0);
  EXPECT_EQ(In, 7.0);
}

TEST(JITDomainTest, DomainIO) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "io.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 0.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out = strenv
                 .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                      "RootDomain")
                 .value_or(0.0);
  EXPECT_EQ(out, 1.0);

  strenv.setStateVar(statePtr.get(), "In", 3.14159, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  out = strenv
            .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                 "RootDomain")
            .value_or(0.0);
  EXPECT_FLOAT_EQ(out, cos(3.14159));

  strenv.setStateVar(statePtr.get(), "In", 1.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  out = strenv
            .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                 "RootDomain")
            .value_or(0.0);
  EXPECT_FLOAT_EQ(out, cos(1.0));
}

TEST(JITDomainTest, MultidomainModuleOscillatorSplit) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "multidomain_module_split.stride"));
  std::string ir;
  {
    llvm::raw_string_ostream os(ir);
    strenv.mStrideEnv.TheModule->print(os, nullptr);
  }
  EXPECT_NE(ir.find("FrequencyPort_domain"), std::string::npos);
  EXPECT_NE(ir.find("OutputPort_domain"), std::string::npos);

  ASSERT_TRUE(strenv.compileInMemory());
  auto *freqPtr = strenv.getGlobal<double>("Freq");
  auto *outPtr = strenv.getGlobal<double>("Out");
  ASSERT_TRUE(freqPtr != nullptr);
  ASSERT_TRUE(outPtr != nullptr);

  auto initCtrl = strenv.getFunction("ControlDomain_init");
  auto initAudio = strenv.getFunction("AudioDomain_init");
  auto procCtrl = strenv.getFunction("ControlDomain_process");
  auto procAudio = strenv.getFunction("AudioDomain_process");
  ASSERT_TRUE((bool)initCtrl);
  ASSERT_TRUE((bool)initAudio);
  ASSERT_TRUE((bool)procCtrl);
  ASSERT_TRUE((bool)procAudio);

  initCtrl->toPtr<void (*)()>()();
  initAudio->toPtr<void (*)()>()();
  auto *ctrlTick = procCtrl->toPtr<void (*)()>();
  auto *audioTick = procAudio->toPtr<void (*)()>();

  const double twoPi = 6.28318530717958647692;
  const double inc480 = 480.0 * twoPi / 48000.0;

  ctrlTick();
  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(0.0), 1e-6);

  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(inc480), 1e-6);

  *freqPtr = 960.0;
  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(2.0 * inc480), 1e-6);

  ctrlTick();
  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(3.0 * inc480), 1e-6);
  audioTick();
  const double inc960 = 960.0 * twoPi / 48000.0;
  EXPECT_NEAR(*outPtr, std::sin(3.0 * inc480 + inc960), 1e-6);
}

TEST(JITDomainTest, MultidomainModuleLiteralParamInReset) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "multidomain_module_literal_reset.stride"));
  std::string ir;
  {
    llvm::raw_string_ostream os(ir);
    strenv.mStrideEnv.TheModule->print(os, nullptr);
  }

  std::string resetBody;
  {
    auto *fn = strenv.mStrideEnv.TheModule->getFunction("AudioDomain_reset");
    ASSERT_NE(fn, nullptr);
    llvm::raw_string_ostream os(resetBody);
    fn->print(os);
  }
  std::string procBody;
  {
    auto *fn = strenv.mStrideEnv.TheModule->getFunction("AudioDomain_process");
    ASSERT_NE(fn, nullptr);
    llvm::raw_string_ostream os(procBody);
    fn->print(os);
  }
  EXPECT_NE(resetBody.find("FrequencyPort_domain"), std::string::npos);
  EXPECT_EQ(procBody.find("FrequencyPort_domain"), std::string::npos);
  EXPECT_NE(procBody.find("OutputPort_domain"), std::string::npos);

  ASSERT_TRUE(strenv.compileInMemory());
  auto *outPtr = strenv.getGlobal<double>("Out");
  auto *resetPtr = strenv.getGlobal<bool>("ResetOsc");
  ASSERT_TRUE(outPtr != nullptr);
  ASSERT_TRUE(resetPtr != nullptr);

  auto initAudio = strenv.getFunction("AudioDomain_init");
  auto resetAudio = strenv.getFunction("AudioDomain_reset");
  auto procAudio = strenv.getFunction("AudioDomain_process");
  ASSERT_TRUE((bool)initAudio);
  ASSERT_TRUE((bool)resetAudio);
  ASSERT_TRUE((bool)procAudio);

  initAudio->toPtr<void (*)()>()();
  auto *audioReset = resetAudio->toPtr<void (*)()>();
  auto *audioTick = procAudio->toPtr<void (*)()>();

  const double twoPi = 6.28318530717958647692;
  const double inc480 = 480.0 * twoPi / 48000.0;

  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(0.0), 1e-6);
  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(inc480), 1e-6);

  *resetPtr = true;
  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(0.0), 1e-6);
  *resetPtr = false;
  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(inc480), 1e-6);

  audioReset();
  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(0.0), 1e-6);
  audioTick();
  EXPECT_NEAR(*outPtr, std::sin(inc480), 1e-6);
}

TEST(JITDomainTest, MultidomainModuleSameDomainCollapse) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "multidomain_module_same_domain.stride"));
  std::string ir;
  {
    llvm::raw_string_ostream os(ir);
    strenv.mStrideEnv.TheModule->print(os, nullptr);
  }
  std::string procBody;
  {
    auto *fn = strenv.mStrideEnv.TheModule->getFunction("AudioDomain_process");
    ASSERT_NE(fn, nullptr);
    llvm::raw_string_ostream os(procBody);
    fn->print(os);
  }
  auto freqCallPos = procBody.find("__FrequencyPort_domain");
  auto outCallPos = procBody.find("__OutputPort_domain");
  ASSERT_NE(freqCallPos, std::string::npos);
  ASSERT_NE(outCallPos, std::string::npos);
  EXPECT_LT(freqCallPos, outCallPos);
}

TEST(JITDomainTest, RejectsDirectApiCallForMultidomainModuleAndSlices) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(
      STRIDEJIT_TESTS_SOURCE_DIR "multidomain_module_literal_reset.stride",
      /*emitAllFunctions=*/true));
  strenv.initializeJIT();
  ASSERT_TRUE(strenv.compileInMemory());

  EXPECT_TRUE(strenv.isDirectApiCallable("AudioDomain_init"));
  EXPECT_TRUE(strenv.isDirectApiCallable("AudioDomain_process"));
  auto domProc = strenv.getFunction("AudioDomain_process");
  EXPECT_TRUE((bool)domProc);
  if (!domProc) {
    llvm::consumeError(domProc.takeError());
  }

  std::string sliceName;
  for (const auto &[modName, plan] : strenv.mStrideEnv.moduleSlicePlans) {
    if (plan.isMultidomain && !plan.slices.empty()) {
      sliceName = plan.slices.front().llvmFuncName;
      break;
    }
  }
  ASSERT_FALSE(sliceName.empty());

  std::string reason;
  EXPECT_FALSE(strenv.isDirectApiCallable(sliceName, &reason));
  EXPECT_NE(reason.find("multidomain"), std::string::npos);

  auto sliceSym = strenv.getFunction(sliceName);
  EXPECT_FALSE((bool)sliceSym);
  if (!sliceSym) {
    llvm::consumeError(sliceSym.takeError());
  }
  EXPECT_EQ(strenv.stepTick(sliceName), -1);
}

TEST(JITDomainTest, RejectsDirectApiCallForResetDomainModule) {
  std::filesystem::path tmpFile =
      std::filesystem::temp_directory_path() / "stride_reset_domain_api_test.stride";
  {
    std::ofstream f(tmpFile);
    f << "_domainDefinition ResetTestDom {\n"
      << "    framework: _DesktopFramework\n"
      << "    rate: 100\n"
      << "    substitutions: []\n"
      << "    domainIncludes: []\n"
      << "    inputs: []\n"
      << "    outputs: [ signal OutSig { domain: ResetTestDom type: Real } ]\n"
      << "    domainFunctionCode: ''\n"
      << "}\n"
      << "_domainDefinition ResetDomain {\n"
      << "    framework: _DesktopFramework\n"
      << "    rate: none\n"
      << "    parentDomain: ResetTestDom\n"
      << "}\n"
      << "module ResetDomainMod {\n"
      << "    ports: [\n"
      << "        mainOutputPort OutPort { entity: Out }\n"
      << "    ]\n"
      << "    entities: [\n"
      << "        signal Cached { type: Real default: 1.0 domain: ResetDomain },\n"
      << "        signal Out { type: Real domain: OutPort.domain }\n"
      << "    ]\n"
      << "    streams: [\n"
      << "        Cached >> Out;\n"
      << "    ]\n"
      << "}\n"
      << "ResetDomainMod() >> OutSig;\n";
  }

  // A module with an entity in a declared domain of its own (ResetDomain,
  // not OutPort.domain) runs only through the domains that use it
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(tmpFile.string(), /*emitAllFunctions=*/true));
  strenv.initializeJIT();
  ASSERT_TRUE(strenv.compileInMemory());

  EXPECT_TRUE(strenv.isDirectApiCallable("ResetTestDom_init"));
  EXPECT_TRUE(strenv.isDirectApiCallable("ResetTestDom_process"));

  std::string reason;
  EXPECT_FALSE(strenv.isDirectApiCallable("ResetDomainMod", &reason));
  EXPECT_NE(reason.find("cannot be called directly"), std::string::npos)
      << reason;

  auto modSym = strenv.getFunction("ResetDomainMod");
  EXPECT_FALSE((bool)modSym);
  if (!modSym) {
    llvm::consumeError(modSym.takeError());
  }
  EXPECT_EQ(strenv.stepTick("ResetDomainMod"), -1);

  std::error_code ec;
  std::filesystem::remove(tmpFile, ec);
}

// The domain table lists the domains a host runs, and its functions run them
// through the state block alone.
TEST(JITDomainTest, DomainTable) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_table.stride"));
  ASSERT_TRUE(strenv.emitDomainTable());
  ASSERT_TRUE(strenv.emitDomainTable()); // a second call does nothing

  const std::string header = strenv.generateCHeaderString();
  EXPECT_NE(header.find("#include \"stride_domain_table.h\""),
            std::string::npos);
  EXPECT_NE(header.find("extern const StrideDomainInfo stride_program_domains[];"),
            std::string::npos);
  EXPECT_EQ(header.find("__stride_dt_"), std::string::npos);

  const std::string manifest = strenv.programManifest();
  EXPECT_NE(manifest.find("\"name\": \"TableTimer\""), std::string::npos);
  EXPECT_NE(manifest.find("\"name\": \"TableLoop\""), std::string::npos);
  EXPECT_EQ(manifest.find("\"name\": \"TableSub\""), std::string::npos);

  ASSERT_TRUE(strenv.compileInMemory());
  uint32_t count = 0;
  const StrideDomainInfo *table = strenv.domainTable(&count);
  ASSERT_NE(table, nullptr);

  const StrideDomainInfo *timer = nullptr;
  const StrideDomainInfo *loop = nullptr;
  for (uint32_t i = 0; i < count; ++i) {
    ASSERT_NE(table[i].name, nullptr);
    const std::string name = table[i].name;
    EXPECT_NE(name, "TableSub") << "a parent-ticked subdomain is not listed";
    if (name == "TableTimer") {
      timer = &table[i];
    } else if (name == "TableLoop") {
      loop = &table[i];
    }
  }
  ASSERT_NE(timer, nullptr);
  ASSERT_NE(loop, nullptr);

  EXPECT_DOUBLE_EQ(timer->default_rate, 1000.0);
  EXPECT_EQ(timer->execution, STRIDE_EXECUTION_THREAD);
  EXPECT_EQ(timer->parent, nullptr);
  EXPECT_EQ(timer->driver, nullptr);
  EXPECT_EQ(timer->state_size, strenv.getStateAllocSize("TableTimer"));
  EXPECT_DOUBLE_EQ(loop->default_rate, 0.0);
  EXPECT_EQ(loop->execution, STRIDE_EXECUTION_COOPERATIVE);
  ASSERT_NE(timer->init, nullptr);
  ASSERT_NE(timer->process, nullptr);
  ASSERT_NE(loop->init, nullptr);
  ASSERT_NE(loop->process, nullptr);
  EXPECT_EQ(timer->stop, nullptr);
  EXPECT_EQ(header.find("TableLoop_stop"), std::string::npos)
      << "a runtime reaches _stop through the table";

  // Run both domains as a driver would: allocate, init, then tick
  auto timerState = strenv.allocateSharedState("TableTimer");
  auto loopState = strenv.allocateSharedState("TableLoop");
  timer->init(timerState.get());
  loop->init(loopState.get());
  for (int i = 0; i < 3; ++i) {
    timer->process(timerState.get());
  }
  loop->process(loopState.get());

  // A domain with subdomains keeps its signals in globals the subdomains
  // share, so TableTimer has no state block
  EXPECT_EQ(timer->state_size, 0u);
  auto *ticks = strenv.getGlobal<int32_t>("Ticks");
  ASSERT_NE(ticks, nullptr);
  EXPECT_EQ(*ticks, 3);
  auto *subTicks = strenv.getGlobal<int32_t>("SubTicks");
  ASSERT_NE(subTicks, nullptr);
  EXPECT_EQ(*subTicks, 3) << "the subdomain runs inside its parent's process";
  auto loopCount = strenv.getStateVar<int32_t>(loopState.get(), "LoopCount",
                                               std::nullopt, "TableLoop");
  ASSERT_TRUE(loopCount.has_value());
  EXPECT_EQ(*loopCount, 7);

  // onStop: TableLoop has one, TableTimer has none
  ASSERT_NE(loop->stop, nullptr);
  loop->stop(loopState.get());
  loopCount = strenv.getStateVar<int32_t>(loopState.get(), "LoopCount",
                                          std::nullopt, "TableLoop");
  ASSERT_TRUE(loopCount.has_value());
  EXPECT_EQ(*loopCount, 99);
}

// Without emitDomainTable, the program has no table.
TEST(JITDomainTest, NoDomainTableByDefault) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_table.stride"));
  EXPECT_EQ(strenv.generateCHeaderString().find("stride_program_domains"),
            std::string::npos);
  ASSERT_TRUE(strenv.compileInMemory());
  uint32_t count = 99;
  EXPECT_EQ(strenv.domainTable(&count), nullptr);
  EXPECT_EQ(count, 0u);
}

int g_audioFrames = 0;
void countAudioFrame() { ++g_audioFrames; }

// The Desktop audio block domain: the driver runs it once per block, and its
// process runs the audio domain once per frame of the block, calling the
// audio domain's tickFunction at the start of each frame.
TEST(JITDomainTest, AudioBlockDomainRunsFramesInALoop) {
  strd::StrideEnvironment strenv;
  strenv.registerHostFunction("__stride_audio_next_frame", &countAudioFrame);
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "domain_audio_block.stride"));
  ASSERT_TRUE(strenv.emitDomainTable());
  ASSERT_TRUE(strenv.compileInMemory());
  uint32_t count = 0;
  const StrideDomainInfo *table = strenv.domainTable(&count);
  ASSERT_NE(table, nullptr);
  const StrideDomainInfo *block = nullptr;
  for (uint32_t i = 0; i < count; ++i) {
    const std::string name = table[i].name;
    EXPECT_NE(name, "DesktopAudioDomain")
        << "the block domain runs the audio domain";
    if (name == "DesktopAudioBlockDomain") {
      block = &table[i];
    }
  }
  ASSERT_NE(block, nullptr);
  ASSERT_NE(block->driver, nullptr);
  EXPECT_STREQ(block->driver, "rtaudio");
  EXPECT_DOUBLE_EQ(block->default_rate, 48000.0 / 64.0);
  // The sample rate, which the runtime writes for the audio domain's code
  ASSERT_NE(block->rate_setting, nullptr);
  EXPECT_STREQ(block->rate_setting, "_AudioDeviceRate");
  ASSERT_NE(block->rate_variable, nullptr);
  EXPECT_DOUBLE_EQ(*block->rate_variable, 48000.0);

  std::shared_ptr<void> state;
  if (block->state_size) {
    state = strenv.allocateSharedState("DesktopAudioBlockDomain");
  }
  block->init(state.get());
  g_audioFrames = 0;
  block->process(state.get());
  block->process(state.get());
  auto *blocks = strenv.getGlobal<int32_t>("Blocks");
  auto *samples = strenv.getGlobal<int32_t>("Samples");
  ASSERT_NE(blocks, nullptr);
  ASSERT_NE(samples, nullptr);
  EXPECT_EQ(*blocks, 2);
  EXPECT_EQ(*samples, 128);
  EXPECT_EQ(g_audioFrames, 128);
}

// The Desktop timer domain's rate is a runtime setting: an oscillator's phase
// step comes from the rate the runtime writes, not the compiled 1000 Hz.
TEST(JITDomainTest, RuntimeRate) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "domain_runtime_rate.stride"));
  ASSERT_TRUE(strenv.emitDomainTable());
  EXPECT_NE(strenv.programManifest().find("\"rateSetting\": \"_TimerRate\""),
            std::string::npos);
  ASSERT_TRUE(strenv.compileInMemory());
  uint32_t count = 0;
  const StrideDomainInfo *table = strenv.domainTable(&count);
  ASSERT_NE(table, nullptr);
  const StrideDomainInfo *timer = nullptr;
  for (uint32_t i = 0; i < count; ++i) {
    if (std::string(table[i].name) == "DesktopTimerDomain") {
      timer = &table[i];
    }
  }
  ASSERT_NE(timer, nullptr);
  ASSERT_NE(timer->rate_setting, nullptr);
  EXPECT_STREQ(timer->rate_setting, "_TimerRate");
  ASSERT_NE(timer->rate_variable, nullptr);
  EXPECT_DOUBLE_EQ(*timer->rate_variable, 1000.0);

  std::shared_ptr<void> state;
  if (timer->state_size) {
    state = strenv.allocateSharedState("DesktopTimerDomain");
  }
  auto *out = strenv.getGlobal<double>("Out");
  ASSERT_NE(out, nullptr);
  const double twoPi = 6.283185307179586;

  timer->init(state.get());
  timer->process(state.get()); // sin(0)
  timer->process(state.get()); // sin(one step)
  EXPECT_NEAR(*out, std::sin(twoPi / 1000.0), 1e-9);

  // As the runtime does on DomainStart: the new rate, then reset
  *timer->rate_variable = 2000.0;
  timer->reset(state.get());
  timer->process(state.get());
  timer->process(state.get());
  EXPECT_NEAR(*out, std::sin(twoPi / 2000.0), 1e-9);
}

// domainSettings' values for runtime settings are in the domain table, for
// the runtime to hand to the drivers before the domains start
TEST(JITDomainTest, DomainSettingsInTable) {
  strd::StrideEnvironment strenv;
  strenv.registerHostFunction("__stride_audio_next_frame", &countAudioFrame);
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_settings.stride"));
  ASSERT_TRUE(strenv.emitDomainTable());
  ASSERT_TRUE(strenv.compileInMemory());
  uint32_t count = 0;
  const StrideDomainInfo *table = strenv.domainTable(&count);
  ASSERT_NE(table, nullptr);
  auto settingsOf = [&](const std::string &domain) {
    std::map<std::string, double> values;
    for (uint32_t i = 0; i < count; ++i) {
      if (domain == table[i].name) {
        for (uint32_t s = 0; s < table[i].setting_count; ++s) {
          values[table[i].settings[s].name] = table[i].settings[s].value;
        }
      }
    }
    return values;
  };

  auto timer = settingsOf("DesktopTimerDomain");
  ASSERT_EQ(timer.size(), 1u);
  EXPECT_DOUBLE_EQ(timer["_TimerRate"], 250.0);

  // DesktopAudioDomain has no entry: its block domain's driver runs it
  auto block = settingsOf("DesktopAudioBlockDomain");
  ASSERT_EQ(block.size(), 3u);
  EXPECT_DOUBLE_EQ(block["_AudioBufferSize"], 512.0);
  EXPECT_DOUBLE_EQ(block["_AudioNumOutputChannels"], 1.0);
  EXPECT_DOUBLE_EQ(block["_FlushDenormals"], 1.0); // on

  // A domain without domainSettings has none
  for (uint32_t i = 0; i < count; ++i) {
    const std::string name = table[i].name;
    if (name != "DesktopTimerDomain" && name != "DesktopAudioBlockDomain") {
      EXPECT_EQ(table[i].setting_count, 0u) << name;
      EXPECT_EQ(table[i].settings, nullptr) << name;
    }
  }
}

// The same program gives the same module every time. Domain states used to be
// laid out in the order of their nodes' addresses, so two builds of one
// program gave different firmware.
TEST(JITDomainTest, SameProgramSameModule) {
  std::string first;
  std::vector<std::unique_ptr<char[]>> churn;
  for (int run = 0; run < 12; ++run) {
    // Nodes land at other addresses in each run.
    for (int i = 0; i < 400 * run; ++i) {
      churn.push_back(std::make_unique<char[]>(16 + (i * 37 + run * 101) % 600));
    }
    for (size_t i = run % 3; i < churn.size(); i += 3) {
      churn[i].reset();
    }
    strd::StrideEnvironment strenv;
    ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                  "domain_states_order.stride"));
    strenv.emitDomainStateBuffers();
    std::string ir;
    {
      llvm::raw_string_ostream os(ir);
      strenv.mStrideEnv.TheModule->print(os, nullptr);
    }
    std::string layouts;
    for (const auto &layout : strenv.getStateLayouts()) {
      layouts += layout.domain + " ";
    }
    ir += layouts;
    if (run == 0) {
      first = ir;
      size_t states = 0;
      for (const auto &global : strenv.mStrideEnv.TheModule->globals()) {
        states += global.getName().contains("_state") ? 1 : 0;
      }
      ASSERT_EQ(states, 5u) << ir;
      // As declared
      EXPECT_EQ(layouts, "EchoDomain BravoDomain DeltaDomain AlphaDomain "
                         "CharlieDomain ");
      continue;
    }
    ASSERT_EQ(ir, first) << "run " << run;
  }
}

// What the domain states are kept in: lookups by node, iteration in the order
// the nodes were added.
TEST(JITDomainTest, NodeMapKeepsInsertionOrder) {
  std::vector<strd::ASTNode> nodes;
  for (int i = 0; i < 64; ++i) {
    nodes.push_back(std::make_shared<strd::AST>());
  }
  // Backwards by address, so address order is never insertion order.
  std::sort(nodes.begin(), nodes.end(),
            [](const strd::ASTNode &a, const strd::ASTNode &b) { return b < a; });
  strd::NodeMap<int> map;
  for (int i = 0; i < 64; ++i) {
    map[nodes[size_t(i)]] = i;
  }
  const int *seventh = &map.find(nodes[7])->second;
  map[nodes[7]] = 70; // a known key keeps its place
  EXPECT_EQ(*seventh, 70);
  const strd::NodeMap<int> copy = map;
  int at = 0;
  for (const auto &[node, value] : copy) {
    EXPECT_EQ(node, nodes[size_t(at)]);
    EXPECT_EQ(value, at == 7 ? 70 : at);
    ++at;
  }
  EXPECT_EQ(at, 64);
  EXPECT_EQ(copy.find(std::make_shared<strd::AST>()), copy.end());
}

// A stand-in for the audio device: known input samples, and the outputs of
// every frame kept to be checked.
struct AudioDevice {
  static constexpr int kChannels = 2;
  static int frame;
  static std::vector<std::vector<double>> outputs;

  static double input(int32_t channel, int frame) {
    return channel == 0 ? 0.25 + frame * 0.5 : 100.0 - frame;
  }
  static void nextFrame() {
    ++frame;
    outputs.push_back(std::vector<double>(kChannels, 0.0));
  }
  static double read(int32_t channel) {
    return channel >= 0 && channel < kChannels ? input(channel, frame) : 0.0;
  }
  static void write(int32_t channel, double value) {
    if (channel >= 0 && channel < kChannels && !outputs.empty()) {
      outputs.back()[size_t(channel)] = value;
    }
  }

  // Runs a program for some blocks; the outputs are empty if it fails.
  static void run(const std::string &fixture, int blocks) {
    frame = -1;
    outputs.clear();
    strd::StrideEnvironment strenv;
    strenv.registerHostFunction("__stride_audio_next_frame", &nextFrame);
    strenv.registerHostFunction("__stride_audio_in", &read);
    strenv.registerHostFunction("__stride_audio_out", &write);
    ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR + fixture));
    ASSERT_TRUE(strenv.emitDomainTable());
    ASSERT_TRUE(strenv.compileInMemory());
    uint32_t count = 0;
    const StrideDomainInfo *table = strenv.domainTable(&count);
    ASSERT_NE(table, nullptr);
    for (uint32_t i = 0; i < count; ++i) {
      if (std::string(table[i].name) != "DesktopAudioBlockDomain") {
        continue;
      }
      std::shared_ptr<void> state;
      if (table[i].state_size) {
        state = strenv.allocateSharedState(table[i].name);
      }
      table[i].init(state.get());
      for (int block = 0; block < blocks; ++block) {
        table[i].process(state.get());
      }
    }
    ASSERT_EQ(outputs.size(), size_t(blocks) * 64u);
  }
};
int AudioDevice::frame = -1;
std::vector<std::vector<double>> AudioDevice::outputs;

// Audio channels read and written by index
TEST(JITAudioTest, Channels) {
  AudioDevice::run("audio_channels.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const double left = AudioDevice::input(0, f);
    const double right = AudioDevice::input(1, f);
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], right) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], left) << "frame " << f;
  }
}

// Audio channels are operands of an expression
TEST(JITAudioTest, ChannelExpression) {
  AudioDevice::run("audio_channel_expression.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const double left = AudioDevice::input(0, f);
    const double right = AudioDevice::input(1, f);
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], left * 0.5 + right) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], 0.0) << "frame " << f;
  }
}

// AudioIn >> AudioOut copies every channel
TEST(JITAudioTest, WholeArrays) {
  AudioDevice::run("audio_whole_arrays.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const double left = AudioDevice::input(0, f);
    const double right = AudioDevice::input(1, f);
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], left) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], right) << "frame " << f;
  }
}

// A single value goes to every output: a call's, an expression's, a signal's
TEST(JITAudioTest, OneValueToEveryOutput) {
  for (const char *fixture : {"audio_call_to_outputs.stride",
                              "audio_expression_to_outputs.stride",
                              "audio_signal_to_outputs.stride"}) {
    SCOPED_TRACE(fixture);
    AudioDevice::run(fixture, 2);
    if (HasFatalFailure()) {
      return;
    }
    for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
      const double half = AudioDevice::input(0, f) * 0.5;
      const auto &out = AudioDevice::outputs[size_t(f)];
      ASSERT_DOUBLE_EQ(out[0], half) << "frame " << f;
      ASSERT_DOUBLE_EQ(out[1], half) << "frame " << f;
    }
  }
}

// Every input goes through its own call of a module that takes one value. The
// same with signal arrays.
TEST(JITAudioTest, WholeArraysThroughCalls) {
  for (const char *fixture : {"audio_arrays_through_calls.stride",
                              "audio_signal_arrays_through_calls.stride"}) {
    SCOPED_TRACE(fixture);
    AudioDevice::run(fixture, 2);
    if (HasFatalFailure()) {
      return;
    }
    for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
      const auto &out = AudioDevice::outputs[size_t(f)];
      ASSERT_DOUBLE_EQ(out[0], AudioDevice::input(0, f) * 0.5) << "frame " << f;
      ASSERT_DOUBLE_EQ(out[1], AudioDevice::input(1, f) * 0.5) << "frame " << f;
    }
  }
}

// Lists of audio channels on both sides of a stream
TEST(JITAudioTest, ChannelLists) {
  AudioDevice::run("audio_channel_lists.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const double left = AudioDevice::input(0, f);
    const double right = AudioDevice::input(1, f);
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], right) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], left) << "frame " << f;
  }
}

// One value goes to each element of a list, signals are listed like channels,
// and calls share out a list between them
TEST(JITAudioTest, ValuesToLists) {
  struct Case {
    const char *fixture;
    double (*first)(double left, double right);
    double (*second)(double left, double right);
  };
  const Case cases[] = {
      {"audio_expression_to_list.stride",
       [](double left, double) { return left * 0.5; },
       [](double left, double) { return left * 0.5; }},
      {"audio_call_to_list.stride",
       [](double left, double) { return left * 0.5; },
       [](double left, double) { return left * 0.5; }},
      {"audio_signal_lists.stride",
       [](double left, double) { return left * 2.0; },
       [](double left, double) { return left; }},
      {"audio_calls_share_list.stride",
       [](double left, double) { return left * 2.0; },
       [](double, double right) { return right; }},
  };
  for (const auto &test : cases) {
    SCOPED_TRACE(test.fixture);
    AudioDevice::run(test.fixture, 2);
    if (HasFatalFailure()) {
      return;
    }
    for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
      const double left = AudioDevice::input(0, f);
      const double right = AudioDevice::input(1, f);
      const auto &out = AudioDevice::outputs[size_t(f)];
      ASSERT_DOUBLE_EQ(out[0], test.first(left, right)) << "frame " << f;
      ASSERT_DOUBLE_EQ(out[1], test.second(left, right)) << "frame " << f;
    }
  }
}

// A list that the values can't fill evenly is an error
TEST(JITAudioTest, ListSizeMismatch) {
  for (const char *fixture : {"audio_list_size_mismatch.stride",
                              "audio_calls_list_size_mismatch.stride"}) {
    strd::StrideEnvironment strenv;
    EXPECT_FALSE(
        strenv.generateIr(std::string(STRIDEJIT_TESTS_SOURCE_DIR) + fixture))
        << fixture;
  }
}

// A module takes AudioIn and gives AudioOut as arrays
TEST(JITAudioTest, ArraysThroughModule) {
  AudioDevice::run("audio_arrays_through_module.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const double left = AudioDevice::input(0, f);
    const double right = AudioDevice::input(1, f);
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], right) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], left) << "frame " << f;
  }
}

// An audio channel is the value of a module's property
TEST(JITAudioTest, ChannelProperty) {
  AudioDevice::run("audio_channel_property.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const double left = AudioDevice::input(0, f);
    const double right = AudioDevice::input(1, f);
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], left * right) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], 0.0) << "frame " << f;
  }
}

// A module that takes one value is called for each channel
TEST(JITAudioTest, ArrayPerChannel) {
  AudioDevice::run("audio_array_per_channel.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], AudioDevice::input(0, f) * 2.0) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], AudioDevice::input(1, f) * 2.0) << "frame " << f;
  }
}

// One value goes to every channel, computed once per frame
TEST(JITAudioTest, ArrayBroadcast) {
  AudioDevice::run("audio_array_broadcast.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], 1 + f) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], 1 + f) << "frame " << f;
  }
}

// A module's state lasts from frame to frame and across blocks
TEST(JITAudioTest, ModuleState) {
  AudioDevice::run("audio_module_state.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], 1 + f) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], 0.0) << "frame " << f;
  }
}

// A trigger or a switch resets a module's state: 1 to 9, then 1 again
TEST(JITAudioTest, ModuleStateReset) {
  AudioDevice::run("audio_module_reset.stride", 2);
  if (HasFatalFailure()) {
    return;
  }
  for (int f = 0; f < int(AudioDevice::outputs.size()); ++f) {
    const auto &out = AudioDevice::outputs[size_t(f)];
    ASSERT_DOUBLE_EQ(out[0], 1 + f % 9) << "frame " << f;
    ASSERT_DOUBLE_EQ(out[1], 1 + f % 9) << "frame " << f;
  }
}

} // namespace

TEST(JITDomainTest, MultidomainModuleReactionSharesState) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "multidomain_module_reaction.stride"));
  ASSERT_TRUE(strenv.compileInMemory());
  auto *gate = strenv.getGlobal<bool>("Gate");
  auto *values = strenv.getGlobal<double>("Values");
  auto *count = strenv.getGlobal<int32_t>("Count");
  auto *followed = strenv.getGlobal<double>("Followed");
  ASSERT_NE(gate, nullptr);
  ASSERT_NE(values, nullptr);
  ASSERT_NE(count, nullptr);
  ASSERT_NE(followed, nullptr);

  auto function = [&](const char *name) {
    auto symbol = strenv.getFunction(name);
    EXPECT_TRUE((bool)symbol) << name;
    return symbol->toPtr<void (*)()>();
  };
  function("ControlDomain_init")();
  function("AudioDomain_init")();
  auto *controlTick = function("ControlDomain_process");
  auto *audioTick = function("AudioDomain_process");

  controlTick();
  audioTick();
  EXPECT_EQ(*count, 0);
  EXPECT_DOUBLE_EQ(*followed, 1.0);

  *gate = true;
  values[0] = 3.0;
  controlTick();
  controlTick();
  audioTick();
  EXPECT_EQ(*count, 20);
  EXPECT_DOUBLE_EQ(*followed, 100.0);

  *gate = false;
  values[0] = 0.5;
  controlTick();
  audioTick();
  EXPECT_EQ(*count, 20);
  EXPECT_DOUBLE_EQ(*followed, 0.5);
}
