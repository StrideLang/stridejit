#include "gtest/gtest.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "stride/stridegen/codeanalysis.hpp"
#include "stride/stridegen/codevalidator.hpp"
#include "stride/stridejit/stride_status.h"
#include "stride/stridejit/strideenvironment.hpp"
#include "stride/stridejit/stridegenerator.hpp"
#include "stride/utils/astfunctions.h"
#include "stride/utils/astquery.h"
#include "stride/utils/astvalidation.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Instructions.h"

namespace {

TEST(JITControlFlowTest, ReactionBasic) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "reaction.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("TestDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.invoke("TestDomain_process", args);
  auto Out = strenv
                 .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                      "TestDomain")
                 .value_or(0.0);
  EXPECT_EQ(Out, 3);
}

TEST(JITControlFlowTest, ReactionSingleStream) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                               "reaction_single_stream.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("TestDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.invoke("TestDomain_process", args);
  auto Out = strenv
                 .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                      "TestDomain")
                 .value_or(0.0);
  EXPECT_EQ(Out, 3);
}

TEST(JITControlFlowTest, ReactionCondition) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "reactioncondition.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("TestDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.invoke("TestDomain_process", args);
  auto Out = strenv
                 .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                      "TestDomain")
                 .value_or(0.0);
  EXPECT_EQ(Out, 0);

  strenv.invoke("TestDomain_process", args);
  Out = strenv
            .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                 "TestDomain")
            .value_or(0.0);
  EXPECT_EQ(Out, 3);
}

TEST(JITControlFlowTest, ReactionTerminateWhen) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                               "reaction_terminate_when.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("TestDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.invoke("TestDomain_process", args);
  auto Out = strenv
                 .getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                       "TestDomain")
                 .value_or(0);
  EXPECT_EQ(Out, 2);

  auto Done =
      strenv
          .getStateVar<bool>(statePtr.get(), "Done", std::nullopt, "TestDomain")
          .value_or(false);
  EXPECT_TRUE(Done);
}

TEST(JITControlFlowTest, ReactionInModule) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "reaction_in_module.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 3.0, std::nullopt, "RootDomain");
  strenv.setStateVar(statePtr.get(), "Out", 1.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto Out = strenv
                 .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                      "RootDomain")
                 .value_or(0.0);
  EXPECT_EQ(Out, 1.0);

  strenv.setStateVar(statePtr.get(), "In", 4.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  Out = strenv
            .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                 "RootDomain")
            .value_or(0.0);
  EXPECT_EQ(Out, 1.0);

  strenv.setStateVar(statePtr.get(), "In", 5.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  Out = strenv
            .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                 "RootDomain")
            .value_or(0.0);
  EXPECT_EQ(Out, 1.0);

  strenv.setStateVar(statePtr.get(), "In", 6.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  Out = strenv
            .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                 "RootDomain")
            .value_or(0.0);
  EXPECT_EQ(Out, 6.0);

  strenv.setStateVar(statePtr.get(), "In", 10.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  Out = strenv
            .getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                 "RootDomain")
            .value_or(0.0);
  EXPECT_EQ(Out, 10.0);
}

TEST(JITControlFlowTest, LoopBasic) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop.stride");
  EXPECT_TRUE(ret);
  ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  int32_t List[20] = {1000, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                      1,    1, 1, 1, 1, 1, 1, 1, 1, 100};
  for (int i = 0; i < 20; ++i) {
    strenv.setStateVar(statePtr.get(), "List", List[i], i, "RootDomain");
  }

  strenv.invoke("RootDomain_process", args);
  auto Out = strenv
                 .getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                       "RootDomain")
                 .value_or(0);
  EXPECT_EQ(Out, 1118);
}

// A loop's local arrays start from their default on every execution, or from
// 0 without one, never from what an earlier execution left on the stack. They
// were once allocated uninitialized and their default ignored, which made a
// game's depth-first search (Hearthlands' MeasureTrackRuns) give different
// results in different processes.
TEST(JITControlFlowTest, LoopLocalArraysStartFromTheirDefault) {
  strd::StrideEnvironment strenv;

  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "loop_local_array_init.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  auto value = [&](const char *name) {
    return strenv
        .getStateVar<int32_t>(statePtr.get(), name, std::nullopt, "RootDomain")
        .value_or(-1);
  };
  EXPECT_EQ(value("ScratchFirst"), 0);
  EXPECT_EQ(value("ScratchSecond"), 0);
  EXPECT_EQ(value("UsedFirst"), 0);
  EXPECT_EQ(value("UsedSecond"), 0);
  EXPECT_EQ(value("MarksSum"), 40);
  EXPECT_EQ(value("StepsSum"), 60);
}

// A loop's output array sized by OutputPort.size takes the size of the array
// the call writes to, and the loop fills it in place.
TEST(JITControlFlowTest, LoopOutputPortSize) {
  strd::StrideEnvironment strenv;

  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_output_size.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(strenv
                  .getStateVar<int32_t>(statePtr.get(), "Table", i,
                                        "RootDomain")
                  .value_or(-1),
              3 * i)
        << "Table[" << i << "]";
  }
}

// A constant without a value is filled while compiling: the loop that fills
// it runs at compile time, the table becomes read-only data, and the read
// with a known index is folded
TEST(JITControlFlowTest, ConstantFilledByLoop) {
  strd::StrideEnvironment strenv;

  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "constant_fill.stride"));

  llvm::GlobalVariable *table = nullptr;
  for (auto &global : strenv.mStrideEnv.TheModule->globals()) {
    if (global.getName().str().size() >= 5 &&
        global.getName().str().compare(global.getName().size() - 5, 5,
                                       "Table") == 0) {
      table = &global;
    }
  }
  ASSERT_NE(table, nullptr);
  EXPECT_TRUE(table->isConstant());
  EXPECT_TRUE(table->hasInternalLinkage());
  auto *values =
      llvm::dyn_cast<llvm::ConstantDataArray>(table->getInitializer());
  ASSERT_NE(values, nullptr);
  ASSERT_EQ(values->getNumElements(), 6u);
  for (unsigned i = 0; i < 6; ++i) {
    EXPECT_EQ(values->getElementAsInteger(i), 3u * i) << "Table[" << i << "]";
  }
  // Table[4] is folded to 12, so no code reads the table
  EXPECT_TRUE(table->use_empty());
  // Nothing fills the table at run time: the loop is not compiled
  for (const auto &function : strenv.mStrideEnv.TheModule->functions()) {
    EXPECT_EQ(function.getName().str().find("Fill"), std::string::npos)
        << function.getName().str();
  }

  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(
      strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                  "RootDomain")
          .value_or(-1),
      12);
}

// A constant sized by an expression over another array's size, filled
// while compiling: the size is known before the fill runs
TEST(JITControlFlowTest, ConstantSizedFromArraySize) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "constant_size_from_array.stride"));
  auto *table = strenv.mStrideEnv.TheModule->getGlobalVariable("Table", true);
  ASSERT_NE(table, nullptr);
  EXPECT_TRUE(table->isConstant());
  auto *values =
      llvm::dyn_cast<llvm::ConstantDataArray>(table->getInitializer());
  ASSERT_NE(values, nullptr);
  ASSERT_EQ(values->getNumElements(), 11u);
  EXPECT_EQ(values->getElementAsInteger(10), 30u);

  ASSERT_TRUE(strenv.compileInMemory());
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv
                .getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                      "RootDomain")
                .value_or(-1),
            30);
}

// A loop that reads an array given as a property and writes one given as a
// property output (what library loops that share state need)
TEST(JITControlFlowTest, LoopArrayPropertiesInAndOut) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "loop_array_properties.stride"));
  ASSERT_TRUE(strenv.compileInMemory());
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv
                .getStateVar<int32_t>(statePtr.get(), "Visited", std::nullopt,
                                      "RootDomain")
                .value_or(-1),
            4);
  const bool expected[4] = {true, false, true, false};
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(
        strenv.getStateVar<bool>(statePtr.get(), "Zero", i, "RootDomain")
            .value_or(!expected[i]),
        expected[i])
        << "Zero[" << i << "]";
  }
}

// A host function for constant_fill_pure.stride's platform modules
#ifdef _WIN32
#define STRIDE_TEST_EXPORT extern "C" __declspec(dllexport)
#else
#define STRIDE_TEST_EXPORT                                                       extern "C" __attribute__((visibility("default")))
#endif
STRIDE_TEST_EXPORT int32_t __stride_test_twice(int32_t value) {
  return 2 * value;
}

// A fill that calls into the host is evaluated while compiling only when its
// platform module is declared pure; otherwise it runs at load time
TEST(JITControlFlowTest, ConstantFillCallsOnlyPureHostFunctions) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "constant_fill_pure.stride"));
  auto *table = strenv.mStrideEnv.TheModule->getGlobalVariable("Table", true);
  auto *pureTable =
      strenv.mStrideEnv.TheModule->getGlobalVariable("PureTable", true);
  ASSERT_NE(table, nullptr);
  ASSERT_NE(pureTable, nullptr);
  EXPECT_FALSE(table->isConstant());
  EXPECT_TRUE(pureTable->isConstant());
  auto *values =
      llvm::dyn_cast<llvm::ConstantDataArray>(pureTable->getInitializer());
  ASSERT_NE(values, nullptr);
  EXPECT_EQ(values->getElementAsInteger(4), 8u);

  ASSERT_TRUE(strenv.compileInMemory());
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  auto value = [&](const char *name) {
    return strenv.getStateVar<int32_t>(statePtr.get(), name, std::nullopt,
                                       "RootDomain")
        .value_or(-1);
  };
  EXPECT_EQ(value("Out"), 8);
  EXPECT_EQ(value("PureOut"), 8);
}

// A compileCheck whose conditions are on compiles, and nothing of it is left
// to run: its streams are evaluated with the constant fills
TEST(JITControlFlowTest, CompileCheckPasses) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "compile_check.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  EXPECT_EQ(logs.find("compileCheck"), std::string::npos) << logs;
  for (const auto &function : strenv.mStrideEnv.TheModule->functions()) {
    EXPECT_EQ(function.getName().str().find("Equal"), std::string::npos)
        << function.getName().str();
  }
  ASSERT_TRUE(strenv.compileInMemory());
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv
                .getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                      "RootDomain")
                .value_or(-1),
            12);
}

// A condition that is off fails the compile with the check's message, the
// condition that failed and the values it lists; a warning only reports
TEST(JITControlFlowTest, CompileCheckFails) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "compile_check_fail.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  EXPECT_FALSE(generated) << logs;
  EXPECT_NE(logs.find("compileCheck 'TableHoldsSevens' failed: Table[2] is "
                      "not the expected value [condition 2] (Expected = 7, "
                      "Table = [0, 3, 6, 9, 12, 15])"),
            std::string::npos)
      << logs;
  EXPECT_NE(logs.find("compileCheck 'TableWarning': Table[1] is not 4"),
            std::string::npos)
      << logs;
  EXPECT_EQ(logs.find("compileCheck 'TableWarning' failed"), std::string::npos)
      << logs;
}

// A condition that reads a signal can't be checked while compiling, and a
// check never runs on the target, so it is an error
TEST(JITControlFlowTest, CompileCheckNeedsConstants) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "compile_check_runtime.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  EXPECT_FALSE(generated) << logs;
  EXPECT_NE(logs.find("compileCheck 'ReadsSignal' can't be checked while "
                      "compiling: its condition reads Live"),
            std::string::npos)
      << logs;
}

// The library's timer solver (Timer.stride) runs while compiling: a 1 kHz
// tick on an 8-bit timer takes prescaler 64, top 249 at 16 MHz and top 124
// at 8 MHz; 10 Hz fits no prescaler
TEST(JITControlFlowTest, TimerConfigurationFilledWhileCompiling) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "timer_config.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  auto integer = [&](const char *name) -> int64_t {
    auto *global = strenv.mStrideEnv.TheModule->getGlobalVariable(name, true);
    if (!global || !global->isConstant() || !global->hasInitializer()) {
      ADD_FAILURE() << name << " is not a filled constant\n" << logs;
      return -999;
    }
    auto *value = llvm::dyn_cast<llvm::ConstantInt>(global->getInitializer());
    return value ? value->getSExtValue() : -998;
  };
  EXPECT_EQ(integer("Prescaler16"), 2);
  EXPECT_EQ(integer("Top16"), 249);
  EXPECT_EQ(integer("Prescaler8"), 2);
  EXPECT_EQ(integer("Top8"), 124);
  EXPECT_EQ(integer("SlowPrescaler"), -1);
  auto *rate = strenv.mStrideEnv.TheModule->getGlobalVariable("Rate16", true);
  ASSERT_NE(rate, nullptr) << logs;
  ASSERT_TRUE(rate->hasInitializer());
  auto *rateValue = llvm::dyn_cast<llvm::ConstantFP>(rate->getInitializer());
  ASSERT_NE(rateValue, nullptr);
  EXPECT_NEAR(rateValue->getValueAPF().convertToDouble(), 1000.0, 1e-9);
}

// A value that can't be converted to the callee's parameter type (a String
// for a Real) fails the compile instead of being stored past the end of
// the parameter's temporary. Validation is off to reach the JIT's check.
TEST(JITControlFlowTest, CallArgumentTypeMismatchFails) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  strenv.setValidate(false);
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "call_argument_type_mismatch.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  EXPECT_FALSE(generated) << logs;
  EXPECT_NE(logs.find("check the type of the callee's port entity"),
            std::string::npos)
      << logs;
}

// onTermination fires its trigger when the loop ends
TEST(JITControlFlowTest, LoopOnTerminationFiresTrigger) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "loop_on_termination.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  EXPECT_TRUE(strenv
                  .getStateVar<bool>(statePtr.get(), "Ended", std::nullopt,
                                     "RootDomain")
                  .value_or(false));
}

// A loop whose terminateWhen never turns on stops at its maxIterations,
// written out or _Loop's default, reports the limit in the domain's status
// word, and still fires onTermination
TEST(JITControlFlowTest, LoopStopsAtMaxIterations) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "loop_iteration_limit.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *state = statePtr.get();
  void *args[] = {state};
  strenv.invoke("RootDomain_process", args);
  const std::string dom = "RootDomain";
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Capped", std::nullopt, dom)
                .value_or(-1),
            100);
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Defaulted", std::nullopt, dom)
                .value_or(-1),
            65536);
  EXPECT_TRUE(strenv.getStateVar<bool>(state, "Ended", std::nullopt, dom)
                  .value_or(false));
  EXPECT_EQ(strenv.getStateVar<int8_t>(state, "RootDomain_status",
                                       std::nullopt, dom)
                .value_or(0),
            STRIDE_STATUS_ITERATION_LIMIT);
}

// A loop that its terminateWhen ends under the cap reports nothing
TEST(JITControlFlowTest, LoopEndingBeforeMaxIterationsKeepsStatusClear) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "loop_on_termination.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  auto status = strenv.getStateVar<int8_t>(statePtr.get(), "RootDomain_status",
                                           std::nullopt, "RootDomain");
  ASSERT_TRUE(status.has_value()) << "the loop gives the domain a status word";
  EXPECT_EQ(*status, STRIDE_STATUS_OK);
}

// A module stream's source list holds an entity from another domain
TEST(JITControlFlowTest, ModuleListSourceFromAnotherDomain) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "module_cross_domain_list.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  auto out = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt,
                                        "RootDomain");
  ASSERT_TRUE(out.has_value());
  EXPECT_DOUBLE_EQ(*out, 3.0);
}

// A stream that reads X above the stream that writes it sees the previous
// tick's X (doc/compiler/stream-order-plan.md)
TEST(JITControlFlowTest, ReadAboveWriteSeesPreviousTick) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "stream_order_previous_tick.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  auto first = strenv.getStateVar<double>(statePtr.get(), "C", std::nullopt,
                                          "RootDomain");
  ASSERT_TRUE(first.has_value());
  EXPECT_DOUBLE_EQ(*first, 1.0) << "X is still its default on the first tick";
  strenv.invoke("RootDomain_process", args);
  auto second = strenv.getStateVar<double>(statePtr.get(), "C", std::nullopt,
                                           "RootDomain");
  ASSERT_TRUE(second.has_value());
  EXPECT_DOUBLE_EQ(*second, 6.0);
}

// Select's main input is its condition: Pick >> Select(whenOn: 7 whenOff: In)
// gives 7 when Pick is on and In when it is off
TEST(JITControlFlowTest, SelectPicksWithItsCondition) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "select_default.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  for (bool pick : {false, true}) {
    strenv.setStateVar(statePtr.get(), "In", 3, std::nullopt, "RootDomain");
    strenv.setStateVar(statePtr.get(), "Pick", pick, std::nullopt,
                       "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto chosen = strenv.getStateVar<int32_t>(statePtr.get(), "Chosen",
                                              std::nullopt, "RootDomain");
    auto both = strenv.getStateVar<int32_t>(statePtr.get(), "Both",
                                            std::nullopt, "RootDomain");
    ASSERT_TRUE(chosen.has_value()) << pick;
    ASSERT_TRUE(both.has_value()) << pick;
    EXPECT_EQ(*chosen, pick ? 7 : 3) << pick;
    EXPECT_EQ(*both, pick ? 7 : 9) << pick;
  }
}

// A neighbour table filled while compiling, read in a broadcast: each
// instance reads a fixed section, the edge reads off, and nothing reads the
// table at run time (the code the Steps pattern generates by hand)
TEST(JITControlFlowTest, ConstantNeighbourTableInBroadcast) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "constant_neighbour_broadcast.stride"));
  auto *left = strenv.mStrideEnv.TheModule->getGlobalVariable("Left", true);
  ASSERT_NE(left, nullptr);
  EXPECT_TRUE(left->isConstant());
  EXPECT_TRUE(left->use_empty());

  ASSERT_TRUE(strenv.compileInMemory());
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  const bool expected[4] = {false, true, true, false};
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(strenv
                  .getStateVar<bool>(statePtr.get(), "CanMove", i,
                                     "RootDomain")
                  .value_or(!expected[i]),
              expected[i])
        << "CanMove[" << i << "]";
  }
}

// Output port sizes in a loop sized by both ports, into a slice and a
// single signal, in a module, and with an output default
TEST(JITControlFlowTest, LoopOutputPortSizeCases) {
  strd::StrideEnvironment strenv;

  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_output_cases.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  auto value = [&](const char *name, std::optional<int> index) {
    return strenv.getStateVar<int32_t>(statePtr.get(), name, index,
                                       "RootDomain")
        .value_or(-100);
  };
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(value("Doubled", i), 6 * i) << "Doubled[" << i << "]";
  }
  // Slice[2:4] is filled as a 3 entry table; the rest keep their default
  const int slice[6] = {-1, -1, 0, 3, 6, -1};
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(value("Slice", i), slice[i]) << "Slice[" << i << "]";
  }
  EXPECT_EQ(value("Scalar", std::nullopt), 0);
  EXPECT_EQ(value("Sizes", 0), 5);
  // Entries a loop does not write keep their values
  EXPECT_EQ(value("Partial", 0), -1);
  EXPECT_EQ(value("Partial", 1), 5);
  EXPECT_EQ(value("Partial", 2), -1);
}

// An output sized by OutputPort.size must write to a declared array,
// element or bundle: into another call that sizes its input from what feeds
// it, or into nothing, the size is unknown. An input sized by InputPort.size
// must be fed.
TEST(JITControlFlowTest, UnsizedPorts) {
  for (const char *fixture :
       {"loop_output_chained.stride", "loop_output_unwritten.stride"}) {
    auto tree = strd::AST::parseFile(
        (std::string(STRIDEJIT_TESTS_SOURCE_DIR) + fixture).c_str());
    ASSERT_NE(tree, nullptr) << fixture;
    strd::StrideEnvironment strenv;
    strenv.prepareTree(tree);
    auto errors = strd::CodeValidator::findUnsizedPorts(tree);
    ASSERT_EQ(errors.size(), 1u) << fixture;
    EXPECT_NE(errors[0].getErrorText().find(
                  "'Fill()' takes the size of its output from what it writes "
                  "to (OutputPort.size)"),
              std::string::npos)
        << errors[0].getErrorText();
  }
  // The same for an input sized by what feeds it
  {
    auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                     "loop_input_unfed.stride");
    ASSERT_NE(tree, nullptr);
    strd::StrideEnvironment strenv;
    strenv.prepareTree(tree);
    auto errors = strd::CodeValidator::findUnsizedPorts(tree);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_NE(errors[0].getErrorText().find(
                  "'Double()' takes the size of its input from what feeds it "
                  "(InputPort.size), so it must be fed"),
              std::string::npos)
        << errors[0].getErrorText();
  }
  // The working cases have none
  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "loop_output_cases.stride");
  ASSERT_NE(tree, nullptr);
  strd::StrideEnvironment strenv;
  strenv.prepareTree(tree);
  for (auto &error : strd::CodeValidator::findUnsizedPorts(tree)) {
    ADD_FAILURE() << error.getErrorText();
  }
}

// A reaction's input is the trigger that runs it: no fixture declares a
// reaction with a main input port
TEST(JITControlFlowTest, NoReactionDeclaresAMainInput) {
  for (const auto &entry :
       std::filesystem::directory_iterator(STRIDEJIT_TESTS_SOURCE_DIR)) {
    if (entry.path().extension() != ".stride") {
      continue;
    }
    auto tree = strd::AST::parseFile(entry.path().string().c_str());
    if (!tree) {
      continue; // Fixtures of parse errors
    }
    for (auto &error : strd::ASTValidation::findReactionMainInputs(tree)) {
      ADD_FAILURE() << entry.path().filename().string() << ": "
                    << error.getErrorText();
    }
  }
}

// A loop fills a switch array sized by what it writes to, whole or a slice
TEST(JITControlFlowTest, LoopOutputSwitches) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "loop_output_switches.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  auto flag = [&](const char *name, int i) {
    return strenv.getStateVar<int8_t>(statePtr.get(), name, i, "RootDomain")
        .value_or(-1);
  };
  const int flags[4] = {0, 1, 0, 0};
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(flag("Flags", i), flags[i]) << "Flags[" << i << "]";
  }
  // Slice[1:4] is a 4 entry table: its entry 1 is Slice[2]
  const int slice[6] = {0, 0, 1, 0, 0, 0};
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(flag("Slice", i), slice[i]) << "Slice[" << i << "]";
  }  // A switch written into the output element, rather than a call's result
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(flag("Copied", i), flags[i]) << "Copied[" << i << "]";
  }
}

// The same loop called from a state's updateGuard
TEST(JITControlFlowTest, LoopOutputInStateMachine) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "loop_output_in_state.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  auto flag = [&](const char *name, int i) {
    return strenv.getStateVar<int8_t>(statePtr.get(), name, i, "RootDomain")
        .value_or(-1);
  };
  const int flags[4] = {0, 1, 0, 0};
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(flag("Flags", i), flags[i]) << "Flags[" << i << "]";
  }
  const int slice[6] = {0, 0, 1, 0, 0, 0};
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(flag("Slice", i), slice[i]) << "Slice[" << i << "]";
  }
}

// A loop that reads a domain array and writes its output array, called from
// a state's updateGuard
TEST(JITControlFlowTest, LoopOutputReadsDomainArray) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "loop_output_reads_domain.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  const int flags[4] = {0, 1, 0, 1};
  for (int i = 0; i < 4; ++i) {
    strenv.setStateVar(statePtr.get(), "Source", static_cast<bool>(flags[i]), i,
                       "RootDomain");
  }
  strenv.invoke("RootDomain_process", args);
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(strenv.getStateVar<int8_t>(statePtr.get(), "Flags", i,
                                         "RootDomain")
                  .value_or(-1),
              flags[i])
        << "Flags[" << i << "]";
  }
}

// A domain's onLoad streams run in <Domain>_load, once per program, which
// <Domain>_init calls first: here they fill a constant table the domain reads
TEST(JITControlFlowTest, DomainOnLoad) {
  strd::StrideEnvironment strenv;
  // Filled at load time, as when a fill cannot be evaluated while compiling
  strenv.setConstantEvaluation(false);
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_on_load.stride"));
  // The onLoad streams are in the load function only, not in processing
  auto calls = [&](const char *caller, const std::string &callee) {
    auto *function = strenv.mStrideEnv.TheModule->getFunction(caller);
    if (!function) {
      return false;
    }
    for (const auto &block : *function) {
      for (const auto &instruction : block) {
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&instruction)) {
          if (call->getCalledFunction() &&
#if LLVM_VERSION_MAJOR >= 16
              call->getCalledFunction()->getName().starts_with(callee)
#else
              call->getCalledFunction()->getName().startswith(callee)
#endif
          ) {
            return true;
          }
        }
      }
    }
    return false;
  };
  EXPECT_TRUE(calls("__RootDomain_onLoad", "Fill"));
  EXPECT_FALSE(calls("RootDomain_process", "Fill"));
  EXPECT_TRUE(calls("RootDomain_init", "RootDomain_load"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                        "RootDomain")
                .value_or(-1),
            12);

  // Another instance finds the domain loaded
  auto second = strenv.allocateSharedState("RootDomain");
  void *secondArgs[] = {second.get()};
  strenv.invoke("RootDomain_init", secondArgs);
  strenv.invoke("RootDomain_process", secondArgs);
  EXPECT_EQ(strenv.getStateVar<int32_t>(second.get(), "Out", std::nullopt,
                                        "RootDomain")
                .value_or(-1),
            12);
}

// The same onLoad with constant evaluation on (the default): the table is
// filled while compiling, so there is nothing left to load
TEST(JITControlFlowTest, DomainOnLoadFillsConstantsWhileCompiling) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_on_load.stride"));
  EXPECT_EQ(strenv.mStrideEnv.TheModule->getFunction("__RootDomain_onLoad"),
            nullptr);
  auto *table = strenv.mStrideEnv.TheModule->getGlobalVariable("Table", true);
  ASSERT_NE(table, nullptr);
  EXPECT_TRUE(table->isConstant());
  ASSERT_TRUE(strenv.compileInMemory());
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                        "RootDomain")
                .value_or(-1),
            12);
}

// onReset runs after defaults at the end of init and whenever <Domain>_reset is
// called, and RateAdapter inside a loop drives Oscillator at OutputPort.size.
TEST(JITControlFlowTest, DomainOnResetAndRateAdapter) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_on_reset.stride"));
  const std::string headerPath = "domain_on_reset_test.h";
  ASSERT_TRUE(strenv.emitCHeader(headerPath));
  {
    std::ifstream hdr(headerPath);
    std::string header((std::istreambuf_iterator<char>(hdr)),
                       std::istreambuf_iterator<char>());
    EXPECT_NE(header.find("int32_t RootDomain_reset(void)"),
              std::string::npos);
  }
  std::remove(headerPath.c_str());
  ASSERT_TRUE(strenv.compileInMemory());
  ASSERT_TRUE(static_cast<bool>(strenv.getFunction("RootDomain_reset")));

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);

  EXPECT_NEAR(strenv.getStateVar<double>(statePtr.get(), "ConstOut",
                                         std::nullopt, "RootDomain")
                  .value_or(-99.0),
              1.0, 1e-6);
  EXPECT_NEAR(strenv.getStateVar<double>(statePtr.get(), "ResetOut",
                                         std::nullopt, "RootDomain")
                  .value_or(-99.0),
              -1.0, 1e-6);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "Counter", std::nullopt,
                                        "RootDomain")
                .value_or(-1),
            1);

  // Calling _reset while initialized restores defaults and reruns onReset
  strenv.invoke("RootDomain_reset", args);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "Counter", std::nullopt,
                                        "RootDomain")
                .value_or(-1),
            0);
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "Counter", std::nullopt,
                                        "RootDomain")
                .value_or(-1),
            1);
  EXPECT_NEAR(strenv.getStateVar<double>(statePtr.get(), "ResetOut",
                                         std::nullopt, "RootDomain")
                  .value_or(-99.0),
              -1.0, 1e-6);
}

// onLoad runs outside any instance, so a domain block there is reported and
// the load does nothing; the domain still compiles and runs
TEST(JITControlFlowTest, DomainOnLoadUsesDomainBlock) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "domain_on_load_domain_block.stride"));
  const std::string logs = strd::Logger::getBufferedOutput();
  EXPECT_NE(logs.find("onLoad of RootDomain uses Out, an entity of the domain"),
            std::string::npos)
      << logs;
  ASSERT_TRUE(strenv.compileInMemory());
  auto statePtr = strenv.allocateSharedState("RootDomain");
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
}

// onInit opens every init: the load comes first, then the onInit streams,
// then the blocks take their defaults, so what onInit writes to a block does
// not last
TEST(JITControlFlowTest, DomainOnInit) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_on_init.stride"));
  std::vector<std::string> initCalls;
  if (auto *init = strenv.mStrideEnv.TheModule->getFunction("RootDomain_init")) {
    for (const auto &block : *init) {
      for (const auto &instruction : block) {
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(&instruction)) {
          if (call->getCalledFunction()) {
            initCalls.push_back(call->getCalledFunction()->getName().str());
          }
        }
      }
    }
  }
  ASSERT_GE(initCalls.size(), 2u);
  EXPECT_EQ(initCalls[0], "RootDomain_load");
  EXPECT_EQ(initCalls[1].rfind("Fill", 0), 0u) << initCalls[1];
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                        "RootDomain")
                .value_or(-1),
            0);
}

// A host can load the domain before its first instance
TEST(JITControlFlowTest, DomainLoadBeforeInit) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "domain_on_load.stride"));
  ASSERT_TRUE(strenv.compileInMemory());
  ASSERT_TRUE(static_cast<bool>(strenv.getFunction("RootDomain_load")));
  strenv.invoke("RootDomain_load", nullptr);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                        "RootDomain")
                .value_or(-1),
            12);
}

// A call's properties are matched to the callee's ports by name, in any order
TEST(JITControlFlowTest, PropertiesMatchedByName) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "property_order.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                        "RootDomain")
                .value_or(-100),
            9);
  EXPECT_EQ(strenv.getStateVar<int32_t>(statePtr.get(), "OutInOrder",
                                        std::nullopt, "RootDomain")
                .value_or(-100),
            9);
}

TEST(JITControlFlowTest, StandaloneReactionSimple) {
  strd::ASTNode tree;
  tree =
      strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR "reaction_simple.stride");
  EXPECT_NE(tree, nullptr);

  strd::StrideEnvironment strenv;
  strenv.prepareTree(tree);
  strenv.mStrideEnv.m_intanceTree =
      strd::CodeAnalysis::getStateStructInformation({}, tree);

  strd::ScopeStack scope;
  auto funcDecl =
      strd::ASTQuery::findDeclarationByName("ReactionSimple", scope, tree);
  EXPECT_NE(funcDecl, nullptr);

  auto func = strd::StrideGenerator::createFunctionDeclaration(
      funcDecl, nullptr, tree, &scope, strenv.mStrideEnv);
  EXPECT_NE(func, nullptr);

  auto *v = func->codegen(strenv.mStrideEnv);
  EXPECT_NE(v, nullptr);

  auto *llvmFunc = llvm::dyn_cast<llvm::Function>(v);
  EXPECT_NE(llvmFunc, nullptr);
  EXPECT_FALSE(llvmFunc->isDeclaration());

  auto ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("ReactionSimple");
  EXPECT_TRUE(static_cast<bool>(EntrySym));

  double out = 1.0;

  auto *Entry = EntrySym->toPtr<void (*)(double *)>();
  Entry(&out);
  EXPECT_FLOAT_EQ(out, 4.0);
}

TEST(JITControlFlowTest, StandaloneReactionTerminateWhen) {
  strd::ASTNode tree;
  tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                              "reaction_terminate_when.stride");
  EXPECT_NE(tree, nullptr);

  strd::StrideEnvironment strenv;
  strenv.prepareTree(tree);
  strenv.mStrideEnv.m_intanceTree =
      strd::CodeAnalysis::getStateStructInformation({}, tree);

  strd::ScopeStack scope;
  auto funcDecl = strd::ASTQuery::findDeclarationByName("ReactionTerminateWhen",
                                                        scope, tree);
  EXPECT_NE(funcDecl, nullptr);

  auto func = strd::StrideGenerator::createFunctionDeclaration(
      funcDecl, nullptr, tree, &scope, strenv.mStrideEnv);
  EXPECT_NE(func, nullptr);

  auto *v = func->codegen(strenv.mStrideEnv);
  EXPECT_NE(v, nullptr);

  auto *llvmFunc = llvm::dyn_cast<llvm::Function>(v);
  EXPECT_NE(llvmFunc, nullptr);
  EXPECT_FALSE(llvmFunc->isDeclaration());

  auto ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("ReactionTerminateWhen");
  EXPECT_TRUE(static_cast<bool>(EntrySym));

  int32_t out = 0;
  bool done = false;

  auto *Entry = EntrySym->toPtr<void (*)(int32_t *, bool *)>();
  Entry(&out, &done);
  EXPECT_EQ(out, 2);
  EXPECT_TRUE(done);
}

TEST(JITControlFlowTest, StandaloneReaction) {
  strd::ASTNode tree;
  tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR "reaction.stride");
  EXPECT_NE(tree, nullptr);

  strd::StrideEnvironment strenv;
  strenv.prepareTree(tree);
  strenv.mStrideEnv.m_intanceTree =
      strd::CodeAnalysis::getStateStructInformation({}, tree);

  strd::ScopeStack scope;
  auto funcDecl =
      strd::ASTQuery::findDeclarationByName("Reaction", scope, tree);
  EXPECT_NE(funcDecl, nullptr);

  auto func = strd::StrideGenerator::createFunctionDeclaration(
      funcDecl, nullptr, tree, &scope, strenv.mStrideEnv);
  EXPECT_NE(func, nullptr);

  auto *v = func->codegen(strenv.mStrideEnv);
  EXPECT_NE(v, nullptr);

  // Ensure it generated an actual function with a body
  auto *llvmFunc = llvm::dyn_cast<llvm::Function>(v);
  EXPECT_NE(llvmFunc, nullptr);
  EXPECT_FALSE(llvmFunc->isDeclaration());

  // Compile and execute the generated standalone function
  auto ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("Reaction");
  EXPECT_TRUE(static_cast<bool>(EntrySym));

  double out = 1.0;

  auto *Entry = EntrySym->toPtr<void (*)(double *)>();
  Entry(&out);
  EXPECT_FLOAT_EQ(out, 4.0);
}

TEST(JITControlFlowTest, StandaloneLoopSimple) {
  strd::ASTNode tree;
  tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR "loop_simple.stride");
  EXPECT_NE(tree, nullptr);

  strd::StrideEnvironment strenv;
  strenv.prepareTree(tree);
  strenv.mStrideEnv.m_intanceTree =
      strd::CodeAnalysis::getStateStructInformation({}, tree);

  strd::ScopeStack scope;
  scope.push_back({nullptr, {}});
  for (const auto &node : tree->getChildren()) {
    if (node->getNodeType() == strd::AST::Declaration ||
        node->getNodeType() == strd::AST::ArrayDeclaration) {
      auto decl = std::static_pointer_cast<strd::DeclarationNode>(node);
      if (decl->getEntityType() == "platformModule") {
        strd::StrideGenerator::generatePlatformFunctionSignature(
            decl, scope.back().second, strenv.mStrideEnv);
      }
    }
  }

  auto funcDecl =
      strd::ASTQuery::findDeclarationByName("LoopSimple", scope, tree);
  EXPECT_NE(funcDecl, nullptr);

  auto func = strd::StrideGenerator::createFunctionDeclaration(
      funcDecl, nullptr, tree, &scope, strenv.mStrideEnv);
  EXPECT_NE(func, nullptr);

  auto *v = func->codegen(strenv.mStrideEnv);
  EXPECT_NE(v, nullptr);

  auto *llvmFunc = llvm::dyn_cast<llvm::Function>(v);
  EXPECT_NE(llvmFunc, nullptr);
  EXPECT_FALSE(llvmFunc->isDeclaration());

  auto ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("LoopSimple");
  EXPECT_TRUE(static_cast<bool>(EntrySym));

  auto *Entry = EntrySym->toPtr<void (*)(int32_t *)>();
  EXPECT_NE(Entry, nullptr);

  int32_t out = 0;
  Entry(&out);
  EXPECT_EQ(out, 11);
}

TEST(JITControlFlowTest, StandaloneLoopTerminateWhen) {
  strd::ASTNode tree;
  tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                              "loop_terminate_when.stride");
  ASSERT_NE(tree, nullptr);

  strd::StrideEnvironment strenv;
  strenv.prepareTree(tree);
  strenv.mStrideEnv.m_intanceTree =
      strd::CodeAnalysis::getStateStructInformation({}, tree);

  strd::ScopeStack scope;
  scope.push_back({nullptr, {}});
  for (const auto &node : tree->getChildren()) {
    if (node->getNodeType() == strd::AST::Declaration ||
        node->getNodeType() == strd::AST::ArrayDeclaration) {
      auto decl = std::static_pointer_cast<strd::DeclarationNode>(node);
      if (decl->getEntityType() == "platformModule") {
        strd::StrideGenerator::generatePlatformFunctionSignature(
            decl, scope.back().second, strenv.mStrideEnv);
      }
    }
  }

  auto funcDecl =
      strd::ASTQuery::findDeclarationByName("LoopTerminateWhen", scope, tree);
  ASSERT_NE(funcDecl, nullptr);

  auto func = strd::StrideGenerator::createFunctionDeclaration(
      funcDecl, nullptr, tree, &scope, strenv.mStrideEnv);
  ASSERT_NE(func, nullptr);
  ASSERT_NE(func->codegen(strenv.mStrideEnv), nullptr);
  ASSERT_TRUE(strenv.compileInMemory());

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("LoopTerminateWhen");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  int32_t out = 0;
  EntrySym->toPtr<void (*)(int32_t *)>()(&out);
  EXPECT_EQ(out, 10);
}

TEST(JITControlFlowTest, StandaloneLoop) {
  strd::ASTNode tree;
  tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR "loop.stride");
  EXPECT_NE(tree, nullptr);

  strd::StrideEnvironment strenv;
  strenv.prepareTree(tree);
  strenv.mStrideEnv.m_intanceTree =
      strd::CodeAnalysis::getStateStructInformation({}, tree);

  strd::ScopeStack scope;
  scope.push_back({nullptr, {}});
  for (const auto &node : tree->getChildren()) {
    if (node->getNodeType() == strd::AST::Declaration ||
        node->getNodeType() == strd::AST::ArrayDeclaration) {
      auto decl = std::static_pointer_cast<strd::DeclarationNode>(node);
      if (decl->getEntityType() == "platformModule") {
        strd::StrideGenerator::generatePlatformFunctionSignature(
            decl, scope.back().second, strenv.mStrideEnv);
      }
    }
  }

  auto funcDecl = strd::ASTQuery::findDeclarationByName("Add", scope, tree);
  EXPECT_NE(funcDecl, nullptr);

  auto func = strd::StrideGenerator::createFunctionDeclaration(
      funcDecl, nullptr, tree, &scope, strenv.mStrideEnv);
  EXPECT_NE(func, nullptr);

  auto *v = func->codegen(strenv.mStrideEnv);
  EXPECT_NE(v, nullptr);

  // Ensure it generated an actual function with a body
  auto *llvmFunc = llvm::dyn_cast<llvm::Function>(v);
  EXPECT_NE(llvmFunc, nullptr);
  EXPECT_FALSE(llvmFunc->isDeclaration());

  auto ret = strenv.compileInMemory();
  EXPECT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym = strenv.getFunction("Add");
  EXPECT_TRUE(static_cast<bool>(EntrySym));

  auto *Entry = EntrySym->toPtr<void (*)(int32_t *, int32_t *, int32_t)>();
  EXPECT_NE(Entry, nullptr);

  int32_t out = 0;
  int32_t in[20];
  for (int i = 0; i < 20; ++i) {
    in[i] = 2; // sum should be 40
  }
  int32_t size = 20;

  Entry(&out, in, size);
  EXPECT_EQ(out, 40);
}

TEST(JITControlFlowTest, LoopIteratorMaxReduction) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_iterator.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);

  const int32_t values[6] = {4, 19, 7, 42, 15, 23};
  for (int i = 0; i < 6; ++i) {
    strenv.setStateVar(statePtr.get(), "List", values[i], i, "RootDomain");
  }

  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv
                .getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                      "RootDomain")
                .value_or(-1),
            42);
}

TEST(JITControlFlowTest, LoopArrayIteratorsAndDeinterleave) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "loop_array_iterators.stride"));

  // Verify unit-stride ScaleLoop has llvm.loop.vectorize.enable metadata,
  // while strided DeinterleaveLeft does not
  auto hasVectorizeMetadata = [&](const char *fnName) {
    auto *fn = strenv.mStrideEnv.TheModule->getFunction(fnName);
    if (!fn)
      return false;
    for (const auto &bb : *fn) {
      if (const auto *br = llvm::dyn_cast<llvm::BranchInst>(bb.getTerminator())) {
        if (br->getMetadata(llvm::LLVMContext::MD_loop) != nullptr) {
          return true;
        }
      }
    }
    return false;
  };
  EXPECT_TRUE(hasVectorizeMetadata("ScaleLoop"));
  EXPECT_FALSE(hasVectorizeMetadata("DeinterleaveLeft"));

  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);

  for (int i = 0; i < 6; ++i) {
    strenv.setStateVar(statePtr.get(), "InArr", i + 1, i, "RootDomain");
  }
  const int32_t stereo[8] = {10, 100, 20, 200, 30, 300, 40, 400};
  for (int i = 0; i < 8; ++i) {
    strenv.setStateVar(statePtr.get(), "StereoIn", stereo[i], i, "RootDomain");
  }

  strenv.invoke("RootDomain_process", args);

  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(strenv
                  .getStateVar<int32_t>(statePtr.get(), "ScaledOut", i,
                                        "RootDomain")
                  .value_or(-1),
              (i + 1) * 3);
  }
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(strenv
                  .getStateVar<int32_t>(statePtr.get(), "InPlaceArr", i,
                                        "RootDomain")
                  .value_or(-1),
              (i + 1) + 10);
    EXPECT_EQ(strenv
                  .getStateVar<int32_t>(statePtr.get(), "LeftOut", i,
                                        "RootDomain")
                  .value_or(-1),
              (i + 1) * 10);
    EXPECT_EQ(strenv
                  .getStateVar<int32_t>(statePtr.get(), "RightOut", i,
                                        "RootDomain")
                  .value_or(-1),
              (i + 1) * 100);
  }
}

// The optimizer gets the target's cost model, so the unit-stride loops above
// are vectorized. Without it LLVM assumes 32-bit vector registers and no loop
// ever was, metadata or not.
TEST(JITControlFlowTest, UnitStrideLoopsAreVectorized) {
  strd::StrideEnvironment strenv;
  // emitAllFunctions: generates and optimizes the whole module now
  ASSERT_TRUE(strenv.generateIr(
      STRIDEJIT_TESTS_SOURCE_DIR "loop_array_iterators.stride", true));
  size_t vectorInstructions = 0;
  for (const auto &fn : *strenv.mStrideEnv.TheModule) {
    for (const auto &bb : fn) {
      for (const auto &inst : bb) {
        if (inst.getType()->isVectorTy()) {
          ++vectorInstructions;
        }
      }
    }
  }
  EXPECT_GT(vectorInstructions, 0u);
}

// A Real sequence's step can be 0, NaN or point away from the limit at run
// time: the loop runs no trips instead of a count fptosi made up
TEST(JITControlFlowTest, LoopRealSequenceBadStepRunsNoTrips) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                           "loop_sequence_real_step.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *state = statePtr.get();
  void *args[] = {state};
  const std::string dom = "RootDomain";
  auto tripsFor = [&](double step) {
    strenv.setStateVar(state, "StepSig", step, std::nullopt, dom);
    strenv.invoke("RootDomain_process", args);
    return strenv.getStateVar<int32_t>(state, "Trips", std::nullopt, dom)
        .value_or(-1);
  };
  strenv.invoke("RootDomain_init", args);
  EXPECT_EQ(tripsFor(0.5), 4);
  EXPECT_EQ(tripsFor(0.0), 0);
  EXPECT_EQ(tripsFor(-1.0), 0);
  EXPECT_EQ(tripsFor(std::nan("")), 0);
  EXPECT_EQ(tripsFor(0.75), 3);
}

TEST(JITControlFlowTest, LoopSequencePortSizeAndSignalCapture) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_sequence.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  strenv.invoke("RootDomain_process", args);

  // EvenSeq: 0 to OutputPort.size * 2 stepping by 2 -> [0, 2, 4, 6, 8, 10]
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(strenv
                  .getStateVar<int32_t>(statePtr.get(), "EvenSeq", i,
                                        "RootDomain")
                  .value_or(-1),
              i * 2);
  }
  // PortEntitySeq: 10 to Output.size + 10 stepping by 1 -> [10, 11, 12, 13, 14]
  for (int i = 0; i < 5; ++i) {
    EXPECT_EQ(strenv
                  .getStateVar<int32_t>(statePtr.get(), "PortEntitySeq", i,
                                        "RootDomain")
                  .value_or(-1),
              10 + i);
  }
  // DynamicSum with defaults StartSig=2, CountSig=4, StepSig=3:
  // sequence values: 2, 5, 8, 11 -> sum = 26
  EXPECT_EQ(strenv
                .getStateVar<int32_t>(statePtr.get(), "DynamicSum",
                                      std::nullopt, "RootDomain")
                .value_or(-1),
            26);

  // Update dynamic signals and re-execute: StartSig=10, CountSig=3, StepSig=5
  // sequence values: 10, 15, 20 -> sum = 45
  strenv.setStateVar(statePtr.get(), "StartSig", 10, std::nullopt,
                     "RootDomain");
  strenv.setStateVar(statePtr.get(), "CountSig", 3, std::nullopt, "RootDomain");
  strenv.setStateVar(statePtr.get(), "StepSig", 5, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv
                .getStateVar<int32_t>(statePtr.get(), "DynamicSum",
                                      std::nullopt, "RootDomain")
                .value_or(-1),
            45);

  // Zero-trip guard when CountSig=0 -> sum resets to 0 and loop body does not run
  strenv.setStateVar(statePtr.get(), "CountSig", 0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(strenv
                .getStateVar<int32_t>(statePtr.get(), "DynamicSum",
                                      std::nullopt, "RootDomain")
                .value_or(-1),
            0);
}

TEST(JITControlFlowTest, LoopIteratorSizeMismatchValidation) {
  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "loop_iterator_size_mismatch.stride");
  ASSERT_NE(tree, nullptr);
  strd::StrideEnvironment strenv;
  strenv.prepareTree(tree);
  strd::CodeValidator validator(tree);
  EXPECT_FALSE(validator.isValid());
  bool foundSizeMismatch = false;
  for (const auto &err : validator.getErrors()) {
    if (err.type == strd::LangError::ArraySizeMismatch) {
      foundSizeMismatch = true;
      break;
    }
  }
  EXPECT_TRUE(foundSizeMismatch);
}

} // namespace

// UInt32 comparisons are unsigned integer comparisons, not real ones (which
// would mean software floating point on AVR)
TEST(JITControlFlowTest, UnsignedComparisonsStayInteger) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "uint_comparison.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  std::string ir;
  llvm::raw_string_ostream rso(ir);
  strenv.mStrideEnv.TheModule->print(rso, nullptr);
  EXPECT_EQ(ir.find("uitofp"), std::string::npos) << ir;
  EXPECT_EQ(ir.find("fcmp"), std::string::npos) << ir;
  EXPECT_NE(ir.find("icmp ule"), std::string::npos) << ir;

  ASSERT_TRUE(strenv.compileInMemory()) << logs;
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  // 3000000000 is negative as a signed 32-bit integer
  for (uint32_t a : {5u, 255u, 256u, 3000000000u}) {
    strenv.setStateVar(statePtr.get(), "A", a, std::nullopt, "RootDomain");
    strenv.setStateVar(statePtr.get(), "B", 255u, std::nullopt, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    for (const char *name : {"AtMost", "LoopAtMost", "AtMostLiteral"}) {
      auto value =
          strenv.getStateVar<bool>(statePtr.get(), name, std::nullopt,
                                   "RootDomain");
      ASSERT_TRUE(value.has_value()) << name;
      EXPECT_EQ(*value, a <= 255u) << name << " " << a;
    }
  }
}

// Flags[1] >> SetTwo() and Flags[Index] >> SetTwo() fire on the element they
// name. They used to read Flags[0].
TEST(JITControlFlowTest, ReactionTriggeredByArrayElement) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "reaction_array_trigger.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  auto setFlags = [&](bool a, bool b, bool c) {
    strenv.setStateVar(statePtr.get(), "Flags", a, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "Flags", b, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "Flags", c, 2, "RootDomain");
  };
  auto out = [&](const char *name) {
    return strenv
        .getStateVar<double>(statePtr.get(), name, std::nullopt, "RootDomain")
        .value_or(-1.0);
  };

  // Only Flags[0] is on: neither reaction fires
  setFlags(true, false, false);
  strenv.setStateVar(statePtr.get(), "Index", 2, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(out("ConstOut"), 0.0);
  EXPECT_EQ(out("VarOut"), 0.0);

  // Flags[1] and Flags[2] (Index) are on: both fire
  setFlags(false, true, true);
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(out("ConstOut"), 2.0);
  EXPECT_EQ(out("VarOut"), 2.0);
}

TEST(JITControlFlowTest, ReactionTriggerMustBeASwitch) {
  strd::StrideEnvironment strenv;
  EXPECT_FALSE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                 "reaction_real_trigger.stride"));
}

TEST(JITControlFlowTest, UndeclaredCallIsAnError) {
  strd::StrideEnvironment strenv;
  EXPECT_FALSE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "undeclared_call.stride"));
}

TEST(JITControlFlowTest, LoopExternalCallWritesPhiVariable) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "loop_external_call_phi.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_process", args);

  auto out =
      strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                  "RootDomain");
  ASSERT_TRUE(out.has_value());
  EXPECT_EQ(*out, 12);
}


TEST(JITControlFlowTest, PreviousTickAndPersistentModuleState) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(
      STRIDEJIT_TESTS_SOURCE_DIR "previous_tick_and_persistent.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  // Tick 1: X starts at 0, Arr[0] starts at 0, GateSw = on with InVal = 4
  strenv.setStateVar(statePtr.get(), "InVal", 4, std::nullopt, "RootDomain");
  strenv.setStateVar(statePtr.get(), "GateSw", true, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(*strenv.getStateVar<int32_t>(statePtr.get(), "SeenPrev",
                                         std::nullopt, "RootDomain"),
            10);
  EXPECT_EQ(*strenv.getStateVar<int32_t>(statePtr.get(), "SeenArr",
                                         std::nullopt, "RootDomain"),
            0);
  EXPECT_EQ(*strenv.getStateVar<int32_t>(statePtr.get(), "ModOut", std::nullopt,
                                         "RootDomain"),
            4);

  // Tick 2: X was written to 25, Arr[0] to 42; GateSw = off with InVal = 99
  // (Held must retain 4 via persistent: on, Acc = 4 + 4 = 8)
  strenv.setStateVar(statePtr.get(), "InVal", 99, std::nullopt, "RootDomain");
  strenv.setStateVar(statePtr.get(), "GateSw", false, std::nullopt,
                     "RootDomain");
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(*strenv.getStateVar<int32_t>(statePtr.get(), "SeenPrev",
                                         std::nullopt, "RootDomain"),
            35);
  EXPECT_EQ(*strenv.getStateVar<int32_t>(statePtr.get(), "SeenArr",
                                         std::nullopt, "RootDomain"),
            42);
  EXPECT_EQ(*strenv.getStateVar<int32_t>(statePtr.get(), "ModOut", std::nullopt,
                                         "RootDomain"),
            8);

  // Tick 3: GateSw = on with InVal = 10 -> Held = 10, Acc = 8 + 10 = 18
  strenv.setStateVar(statePtr.get(), "InVal", 10, std::nullopt, "RootDomain");
  strenv.setStateVar(statePtr.get(), "GateSw", true, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  EXPECT_EQ(*strenv.getStateVar<int32_t>(statePtr.get(), "ModOut", std::nullopt,
                                         "RootDomain"),
            18);
}

// An inline reaction reads .previous of the entities around it, in a module
// and in a domain, and keeps their values on the ticks it doesn't run
TEST(JITControlFlowTest, PreviousInInlineReaction) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated = strenv.generateIr(
      STRIDEJIT_TESTS_SOURCE_DIR "previous_in_inline_reaction.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  struct Tick {
    bool gate;
    int count, seen, x, element, twice;
  };
  for (const Tick &tick : {Tick{false, 0, 0, 13, 1, 1},
                           Tick{true, 1, 13, 23, 6, 3},
                           Tick{true, 2, 23, 33, 11, 7},
                           Tick{false, 2, 23, 43, 11, 7},
                           Tick{true, 3, 43, 53, 16, 15}}) {
    strenv.setStateVar(statePtr.get(), "Gate", tick.gate, std::nullopt,
                       "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto value = [&](const char *name, std::optional<int> index = std::nullopt) {
      auto found = strenv.getStateVar<int32_t>(statePtr.get(), name, index,
                                               "RootDomain");
      EXPECT_TRUE(found.has_value()) << name;
      return found.value_or(-1);
    };
    EXPECT_EQ(value("Count"), tick.count);
    EXPECT_EQ(value("Seen"), tick.seen);
    EXPECT_EQ(value("X"), tick.x);
    EXPECT_EQ(value("Arr", 0), 1);
    EXPECT_EQ(value("Arr", 1), tick.element);
    EXPECT_EQ(value("Twice"), tick.twice);
  }
}

// What only reactions use belongs to the domain they are called in: it starts
// at its default, reset puts it back, and nested reactions reach it
TEST(JITControlFlowTest, EntitiesOnlyReactionsUse) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  const bool generated =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "reaction_entities.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(strenv.compileInMemory()) << logs;

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  auto integer = [&](const char *name, std::optional<int> index = std::nullopt) {
    auto found = strenv.getStateVar<int32_t>(statePtr.get(), name, index,
                                             "RootDomain");
    EXPECT_TRUE(found.has_value()) << name;
    return found.value_or(-1);
  };
  auto listed = [&](int index) {
    return strenv
        .getStateVar<double>(statePtr.get(), "Listed", index, "RootDomain")
        .value_or(-1.0);
  };
  auto flag = [&]() {
    return strenv
        .getStateVar<bool>(statePtr.get(), "Flag", std::nullopt, "RootDomain")
        .value_or(false);
  };
  auto tick = [&](bool gate, bool inner) {
    strenv.setStateVar(statePtr.get(), "Gate", gate, std::nullopt,
                       "RootDomain");
    strenv.setStateVar(statePtr.get(), "Inner", inner, std::nullopt,
                       "RootDomain");
    strenv.invoke("RootDomain_process", args);
  };
  auto expect = [&](int outer, int inner, const char *when) {
    SCOPED_TRACE(when);
    EXPECT_EQ(integer("Single"), 1 + outer);
    EXPECT_EQ(integer("Named"), 4 + outer);
    EXPECT_EQ(integer("Nested"), 2 + inner);
    EXPECT_EQ(integer("Deep"), 5 + inner);
    EXPECT_EQ(integer("Called"), 6 + inner);
    EXPECT_EQ(integer("Elements", 0), 3);
    EXPECT_EQ(integer("Elements", 1), 3 + inner);
    EXPECT_EQ(integer("Elements", 2), 3);
    EXPECT_DOUBLE_EQ(listed(0), 0.5);
    EXPECT_DOUBLE_EQ(listed(1), 1.5 + outer);
    EXPECT_EQ(flag(), outer == 0);
  };

  expect(0, 0, "start");
  tick(false, true);
  expect(0, 0, "outer off");
  EXPECT_EQ(integer("Count"), 7);
  tick(true, false);
  expect(1, 0, "inner off");
  EXPECT_EQ(integer("Count"), 7);
  tick(true, true);
  tick(true, true);
  expect(3, 2, "both on");
  EXPECT_EQ(integer("Count"), 9);
  strenv.invoke("RootDomain_reset", args);
  expect(0, 0, "reset");
}

TEST(JITControlFlowTest, GlobalsStartAtTheirDefaults) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "global_defaults.stride"));
  ASSERT_TRUE(strenv.compileInMemory());
  auto *level = strenv.getGlobal<double>("Level");
  auto *steps = strenv.getGlobal<int32_t>("Steps");
  ASSERT_NE(level, nullptr);
  ASSERT_NE(steps, nullptr);
  EXPECT_DOUBLE_EQ(*level, 0.25);
  EXPECT_EQ(steps[0], 6);
  EXPECT_EQ(steps[1], 6);
}
