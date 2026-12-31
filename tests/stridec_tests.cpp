#include "gtest/gtest.h"
#include <filesystem>
#include <fstream>
#include <string>

#include "stride/parser/ast.h"
#include "stride/stridejit/strideenvironment.hpp"

TEST(StridecTest, SensorDSPHeaderAndObjectGeneration) {
  strd::StrideEnvironment env;
  bool ok = env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "sensor_dsp.stride");
  ASSERT_TRUE(ok);

  std::string headerStr = env.generateCHeaderString("SensorDSP");
  EXPECT_FALSE(headerStr.empty());
  EXPECT_NE(headerStr.find("#ifndef SENSOR_DSP_H"), std::string::npos);
  EXPECT_NE(headerStr.find("SensorDSP_init"), std::string::npos);
  EXPECT_NE(headerStr.find("SensorDSP_process"), std::string::npos);
  EXPECT_NE(headerStr.find("RawSensorValue"), std::string::npos);
  EXPECT_NE(headerStr.find("AlertThreshold"), std::string::npos);
  EXPECT_NE(headerStr.find("FilteredValue"), std::string::npos);
  EXPECT_NE(headerStr.find("AlertTriggered"), std::string::npos);

  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stride_sensor_dsp_test";
  std::filesystem::create_directories(tempDir);

  // 1. Emit C header
  std::string headerPath = (tempDir / "sensor_dsp.h").string();
  EXPECT_TRUE(env.emitCHeader(headerPath, "SensorDSP"));
  EXPECT_TRUE(std::filesystem::exists(headerPath));

  // 2. Emit host native object file
  std::string hostObjPath = (tempDir / "sensor_dsp_host.o").string();
  EXPECT_TRUE(env.emitObjectFile(hostObjPath));
  EXPECT_TRUE(std::filesystem::exists(hostObjPath));
  EXPECT_GT(std::filesystem::file_size(hostObjPath), 0);

  // 3. Emit Raspberry Pi Pico (RP2040 ARM Cortex-M0+) object file
  std::string picoObjPath = (tempDir / "sensor_dsp_pico.o").string();
  EXPECT_TRUE(env.emitObjectFile(picoObjPath, "thumbv6m-none-eabi", "cortex-m0plus"));
  EXPECT_TRUE(std::filesystem::exists(picoObjPath));
  EXPECT_GT(std::filesystem::file_size(picoObjPath), 0);

  // 4. Emit STM32 Cortex-M4 object file
  std::string stm32ObjPath = (tempDir / "sensor_dsp_stm32.o").string();
  EXPECT_TRUE(env.emitObjectFile(stm32ObjPath, "thumbv7em-none-eabi", "cortex-m4"));
  EXPECT_TRUE(std::filesystem::exists(stm32ObjPath));
  EXPECT_GT(std::filesystem::file_size(stm32ObjPath), 0);

  std::filesystem::remove_all(tempDir);
}

TEST(StridecTest, SensorDSPExecution) {
  strd::StrideEnvironment env;
  bool ok = env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "sensor_dsp.stride");
  ASSERT_TRUE(ok);

  ok = env.compileInMemory();
  ASSERT_TRUE(ok);

  auto statePtr = env.allocateSharedState("SensorDSP");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  // Initialize domain state
  env.invoke("SensorDSP_init", args);

  // Set inputs
  env.setStateVar(statePtr.get(), "RawSensorValue", 10.0, std::nullopt, "SensorDSP");
  env.setStateVar(statePtr.get(), "AlertThreshold", 5.0, std::nullopt, "SensorDSP");

  // Step 1: Filter starts rising towards 10.0: (0.15 * 10) + (0.85 * 0) = 1.5
  env.invoke("SensorDSP_process", args);
  auto filtered1 = env.getStateVar<double>(statePtr.get(), "FilteredValue", std::nullopt, "SensorDSP");
  auto alert1 = env.getStateVar<bool>(statePtr.get(), "AlertTriggered", std::nullopt, "SensorDSP");
  ASSERT_TRUE(filtered1.has_value());
  EXPECT_NEAR(filtered1.value(), 1.5, 1e-4);
  EXPECT_FALSE(alert1.value_or(true));

  // Step 2: (0.15 * 10) + (0.85 * 1.5) = 1.5 + 1.275 = 2.775
  env.invoke("SensorDSP_process", args);
  auto filtered2 = env.getStateVar<double>(statePtr.get(), "FilteredValue", std::nullopt, "SensorDSP");
  auto alert2 = env.getStateVar<bool>(statePtr.get(), "AlertTriggered", std::nullopt, "SensorDSP");
  ASSERT_TRUE(filtered2.has_value());
  EXPECT_NEAR(filtered2.value(), 2.775, 1e-4);
  EXPECT_FALSE(alert2.value_or(true));

  // Simulate multiple steps until filter exceeds threshold 5.0
  for (int i = 0; i < 15; ++i) {
    env.invoke("SensorDSP_process", args);
  }
  auto filteredFinal = env.getStateVar<double>(statePtr.get(), "FilteredValue", std::nullopt, "SensorDSP");
  auto alertFinal = env.getStateVar<bool>(statePtr.get(), "AlertTriggered", std::nullopt, "SensorDSP");
  ASSERT_TRUE(filteredFinal.has_value());
  EXPECT_GT(filteredFinal.value(), 5.0);
  EXPECT_TRUE(alertFinal.value_or(false));
}

TEST(StridecTest, MultiFileUnifiedCompilation) {
  strd::StrideEnvironment env;
  std::vector<std::string> files = {
      STRIDEJIT_TESTS_SOURCE_DIR "sensor_dsp.stride",
      STRIDEJIT_TESTS_SOURCE_DIR "math_utils.stride"
  };

  bool ok = env.generateIr(files, /*emitAllFunctions=*/true);
  ASSERT_TRUE(ok);

  std::string headerStr = env.generateCHeaderString();
  EXPECT_NE(headerStr.find("SensorDSP_process"), std::string::npos);
  EXPECT_NE(headerStr.find("Gain"), std::string::npos);
  EXPECT_NE(headerStr.find("Offset"), std::string::npos);

  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stride_multi_file_jit_test";
  std::filesystem::create_directories(tempDir);

  std::string objPath = (tempDir / "multi.o").string();
  EXPECT_TRUE(env.emitObjectFile(objPath));
  EXPECT_TRUE(std::filesystem::exists(objPath));
  EXPECT_GT(std::filesystem::file_size(objPath), 0);

  std::filesystem::remove_all(tempDir);
}

TEST(StridecTest, StandaloneFunctionLibraryWithFlag) {
  strd::StrideEnvironment env;
  bool ok = env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "math_utils.stride", /*emitAllFunctions=*/true);
  ASSERT_TRUE(ok);

  std::string headerStr = env.generateCHeaderString();
  EXPECT_NE(headerStr.find("Gain"), std::string::npos);
  EXPECT_NE(headerStr.find("Offset"), std::string::npos);

  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stride_standalone_fn_jit_test";
  std::filesystem::create_directories(tempDir);

  std::string objPath = (tempDir / "math.o").string();
  EXPECT_TRUE(env.emitObjectFile(objPath));
  EXPECT_TRUE(std::filesystem::exists(objPath));
  EXPECT_GT(std::filesystem::file_size(objPath), 0);

  std::filesystem::remove_all(tempDir);
}

namespace {

template <typename Fn>
Fn *hostFunction(strd::StrideEnvironment &env, const std::string &header,
                 const std::string &name) {
  // The symbol the header's inline function calls
  const std::string marker = "extern int32_t " + name + "__";
  const size_t start = header.find(marker);
  if (start == std::string::npos) {
    return nullptr;
  }
  const size_t symbol = start + std::string("extern int32_t ").size();
  auto found = env.getFunction(
      header.substr(symbol, header.find('(', symbol) - symbol));
  if (!found) {
    llvm::consumeError(found.takeError());
    return nullptr;
  }
#if LLVM_VERSION_MAJOR >= 15
  return found->toPtr<Fn *>();
#else
  return reinterpret_cast<Fn *>(found->getAddress());
#endif
}

struct HostString {
  const char *data;
  int32_t length;
};

} // namespace

// The functions the generated header declares: the inputs reach the domain
// and the outputs come back, though the domain keeps both in its state.
TEST(HostInterfaceTest, InputsAndOutputs) {
  strd::StrideEnvironment env;
  env.setHostInterface(true);
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                             "host_interface.stride"));
  const std::string header = env.generateCHeaderString();
  ASSERT_TRUE(env.compileInMemory());

  auto *init = hostFunction<int32_t()>(env, header, "HostDomain_init");
  auto *reset = hostFunction<int32_t()>(env, header, "HostDomain_reset");
  auto *process = hostFunction<int32_t(
      const double *, const int32_t *, const bool *, const HostString *,
      double *, int32_t *, bool *, HostString *)>(env, header,
                                                  "HostDomain_process");
  ASSERT_NE(init, nullptr);
  ASSERT_NE(reset, nullptr);
  ASSERT_NE(process, nullptr);

  const double in = 7.0;
  const int32_t values[4] = {1, -2, 3, -4};
  const bool enable = true;
  const HostString label = {"abc", 3};
  double sum = -1.0;
  // One more than the array, to see a write past it
  int32_t copies[5] = {0, 0, 0, 0, 77};
  bool enabled = false;
  HostString labelOut = {nullptr, 0};
  auto step = [&]() {
    return process(&in, values, &enable, &label, &sum, copies, &enabled,
                   &labelOut);
  };

  EXPECT_EQ(step(), strd::kHostNotInitialized);
  EXPECT_EQ(reset(), strd::kHostNotInitialized);
  EXPECT_DOUBLE_EQ(sum, -1.0) << "a refused call writes nothing";

  for (int run = 0; run < 2; ++run) {
    EXPECT_EQ(init(), 0);
    EXPECT_EQ(step(), 0);
    EXPECT_DOUBLE_EQ(sum, 107.0) << "module memory starts from its default";
    EXPECT_EQ(step(), 0);
    EXPECT_DOUBLE_EQ(sum, 114.0) << "and is kept between calls";
  }
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(copies[i], values[i]);
  }
  EXPECT_EQ(copies[4], 77);
  EXPECT_TRUE(enabled);
  EXPECT_EQ(std::string(labelOut.data, labelOut.length), "abc");
  EXPECT_DOUBLE_EQ(in, 7.0);

  EXPECT_EQ(process(nullptr, values, &enable, &label, &sum, copies, &enabled,
                    &labelOut),
            strd::kHostNullArgument);
  EXPECT_DOUBLE_EQ(sum, 114.0);
}

// A domain with a subdomain keeps its signals outside a state block
TEST(HostInterfaceTest, DomainWithSubdomain) {
  strd::StrideEnvironment env;
  env.setHostInterface(true);
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                             "host_interface.stride"));
  const std::string header = env.generateCHeaderString();
  ASSERT_TRUE(env.compileInMemory());
  auto *init = hostFunction<int32_t()>(env, header, "HostParent_init");
  auto *process = hostFunction<int32_t(const int32_t *, int32_t *)>(
      env, header, "HostParent_process");
  ASSERT_NE(init, nullptr);
  ASSERT_NE(process, nullptr);
  int32_t in = 21;
  int32_t out = 0;
  EXPECT_EQ(init(), 0);
  EXPECT_EQ(process(&in, &out), 0);
  EXPECT_EQ(out, 42);
  in = 5;
  EXPECT_EQ(process(&in, &out), 0);
  EXPECT_EQ(out, 10);
}

// The symbols follow the interface, so another interface does not link
TEST(HostInterfaceTest, SymbolFollowsTheInterface) {
  strd::HostDomain domain;
  domain.name = "D";
  strd::HostArgument arg;
  arg.name = "In";
  arg.cType = "double";
  domain.arguments = {arg};
  const std::string symbol =
      strd::HostInterface::hostSymbol(domain, "_process");
  EXPECT_EQ(symbol, strd::HostInterface::hostSymbol(domain, "_process"));
  EXPECT_NE(symbol.find("header_must_match_object"), std::string::npos);

  auto differs = [&](auto change) {
    strd::HostDomain other = domain;
    change(other.arguments[0]);
    return strd::HostInterface::hostSymbol(other, "_process") != symbol;
  };
  EXPECT_TRUE(differs([](strd::HostArgument &a) { a.name = "Other"; }));
  EXPECT_TRUE(differs([](strd::HostArgument &a) { a.cType = "float"; }));
  EXPECT_TRUE(differs([](strd::HostArgument &a) { a.isOutput = true; }));
  EXPECT_TRUE(differs([](strd::HostArgument &a) {
    a.isArray = true;
    a.elements = 4;
  }));
}

// The JIT and board runtimes call the domain's own functions: they get no
// second state block
TEST(HostInterfaceTest, OffByDefault) {
  strd::StrideEnvironment env;
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "sensor_dsp.stride"));
  for (const auto &function : env.mStrideEnv.TheModule->functions()) {
    EXPECT_EQ(function.getName().str().find("header_must_match_object"),
              std::string::npos);
  }
}
