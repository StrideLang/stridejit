#include "gtest/gtest.h"
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// stridejit
#include "stride/stridejit/strideenvironment.hpp"

// llvm
#include "llvm/ExecutionEngine/JITSymbol.h"

TEST(JITNestedFunctionTest, ModuleInLoop) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "module_in_loop.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 1, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 2, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 3, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out1.value_or(0), 12);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 10, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 20, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 30, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out2.value_or(0), 66);
  }
}

TEST(JITNestedFunctionTest, ReactionInLoop) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "reaction_in_loop.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 1, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 2, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 3, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out1.value_or(0), 12);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 10, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 20, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 30, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out2.value_or(0), 66);
  }
}

// The reaction runs in the second iteration only: before it, its output has
// its default, and after it, the value it was given
TEST(JITNestedFunctionTest, ReactionInLoopSometimes) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "reaction_in_loop_sometimes.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.setStateVar(statePtr.get(), "List", 10, 0, "RootDomain");
  strenv.setStateVar(statePtr.get(), "List", 20, 1, "RootDomain");
  strenv.setStateVar(statePtr.get(), "List", 30, 2, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                         "RootDomain");
  EXPECT_EQ(out.value_or(-1), 0 + 22 + 22);
}
TEST(JITNestedFunctionTest, LoopInLoop) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_in_loop.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 1, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 2, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 3, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out1.value_or(0), 12);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 10, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 20, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 30, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out2.value_or(0), 66);
  }
}

TEST(JITNestedFunctionTest, ModuleInReaction) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "module_in_reaction.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 5.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out1 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
  EXPECT_DOUBLE_EQ(out1.value_or(0.0), 7.0);

  strenv.setStateVar(statePtr.get(), "In", 10.5, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out2 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
  EXPECT_DOUBLE_EQ(out2.value_or(0.0), 12.5);
}

TEST(JITNestedFunctionTest, ReactionInReaction) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                               "reaction_in_reaction.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 5.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out1 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
  EXPECT_DOUBLE_EQ(out1.value_or(0.0), 7.0);

  strenv.setStateVar(statePtr.get(), "In", 10.5, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out2 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
  EXPECT_DOUBLE_EQ(out2.value_or(0.0), 12.5);
}

TEST(JITNestedFunctionTest, LoopInReaction) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_in_reaction.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 1, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
  EXPECT_EQ(out1.value_or(0), 3);

  strenv.setStateVar(statePtr.get(), "In", 10, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
  EXPECT_EQ(out2.value_or(0), 12);
}

TEST(JITNestedFunctionTest, ModuleInModule) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "module_in_module.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  strenv.setStateVar(statePtr.get(), "In", 5.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out1 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
  EXPECT_DOUBLE_EQ(out1.value_or(0.0), 10.0);

  strenv.setStateVar(statePtr.get(), "In", 10.5, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto out2 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
  EXPECT_DOUBLE_EQ(out2.value_or(0.0), 15.5);
}

TEST(JITNestedFunctionTest, ReactionInModule) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "reaction_in_module.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "Out", 1.0, std::nullopt, "RootDomain");
    strenv.setStateVar(statePtr.get(), "In", 3.0, std::nullopt, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_DOUBLE_EQ(out1.value_or(0.0), 1.0);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "Out", 1.0, std::nullopt, "RootDomain");
    strenv.setStateVar(statePtr.get(), "In", 6.0, std::nullopt, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_DOUBLE_EQ(out2.value_or(0.0), 6.0);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "Out", 1.0, std::nullopt, "RootDomain");
    strenv.setStateVar(statePtr.get(), "In", 10.0, std::nullopt, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out3 = strenv.getStateVar<double>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_DOUBLE_EQ(out3.value_or(0.0), 10.0);
  }
}

TEST(JITNestedFunctionTest, LoopInModule) {
  strd::StrideEnvironment strenv;

  auto ret =
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_in_module.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 1, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 2, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 3, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out1.value_or(0), 6);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 10, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 20, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 30, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out2.value_or(0), 60);
  }
}

TEST(JITNestedFunctionTest, StatefulModuleInLoop) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                               "module_state_in_loop.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 1, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 2, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 3, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out1.value_or(0), 6);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 10, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 20, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 30, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out2.value_or(0), 60);
  }
}

TEST(JITNestedFunctionTest, StatefulModuleInReaction) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                               "module_state_in_reaction.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "In", 5, std::nullopt, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out1.value_or(0), 5);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "In", 12, std::nullopt, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out2.value_or(0), 12);
  }
}

TEST(JITNestedFunctionTest, StatefulModuleInModule) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                               "module_state_in_module.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "In", 5, std::nullopt, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out1.value_or(0), 15);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "In", 8, std::nullopt, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out2.value_or(0), 18);
  }
}

TEST(JITNestedFunctionTest, MultipleStatefulModulesInLoop) {
  strd::StrideEnvironment strenv;

  auto ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                               "multiple_state_modules_in_loop.stride");
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 1, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 2, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 3, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out1 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out1.value_or(0), 18);
  }

  {
    auto statePtr = strenv.allocateSharedState("RootDomain");
    ASSERT_NE(statePtr.get(), nullptr);
    void *args[] = {statePtr.get()};

    strenv.setStateVar(statePtr.get(), "List", 10, 0, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 20, 1, "RootDomain");
    strenv.setStateVar(statePtr.get(), "List", 30, 2, "RootDomain");
    strenv.invoke("RootDomain_process", args);
    auto out2 = strenv.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt, "RootDomain");
    EXPECT_EQ(out2.value_or(0), 180);
  }
}

TEST(JITNestedFunctionTest, StandaloneStatelessModuleInModule) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_in_module.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("TestModule", scope, tree);
  ASSERT_TRUE(ret);

  EXPECT_EQ(strenv.mStrideEnv.TheModule->getFunction("RootDomain_process"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("TestModule"), nullptr);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("TestModule");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  auto *Entry = EntrySym->toPtr<int32_t (*)(double *, double *)>();
  ASSERT_NE(Entry, nullptr);

  double in1 = 5.0;
  double out1 = 0.0;
  Entry(&out1, &in1);
  EXPECT_DOUBLE_EQ(out1, 10.0);

  double in2 = 10.5;
  double out2 = 0.0;
  Entry(&out2, &in2);
  EXPECT_DOUBLE_EQ(out2, 15.5);
}

TEST(JITNestedFunctionTest, StandaloneReactionInModule) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "reaction_in_module.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("Max", scope, tree);
  ASSERT_TRUE(ret);

  EXPECT_EQ(strenv.mStrideEnv.TheModule->getFunction("RootDomain_process"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("Max"), nullptr);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym = strenv.getFunction("Max");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  auto *Entry = EntrySym->toPtr<int32_t (*)(double *, double *)>();
  ASSERT_NE(Entry, nullptr);

  double in1 = 3.0;
  double out1 = 0.0;
  Entry(&out1, &in1);
  EXPECT_DOUBLE_EQ(out1, 0.0);

  double in2 = 8.0;
  double out2 = 0.0;
  Entry(&out2, &in2);
  EXPECT_DOUBLE_EQ(out2, 8.0);
}

TEST(JITNestedFunctionTest, StandaloneLoopInModule) {
  strd::StrideEnvironment strenv;

  auto tree =
      strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR "loop_in_module.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("TestModule", scope, tree);
  ASSERT_TRUE(ret);

  EXPECT_EQ(strenv.mStrideEnv.TheModule->getFunction("RootDomain_process"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("TestModule"), nullptr);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("TestModule");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  auto *Entry = EntrySym->toPtr<int32_t (*)(int32_t *, int32_t *)>();
  ASSERT_NE(Entry, nullptr);

  int32_t list1[3] = {1, 2, 3};
  int32_t out1 = 0;
  Entry(&out1, list1);
  EXPECT_EQ(out1, 6);

  int32_t list2[3] = {10, 20, 30};
  int32_t out2 = 0;
  Entry(&out2, list2);
  EXPECT_EQ(out2, 60);
}

TEST(JITNestedFunctionTest, StandaloneStatefulAccumulator) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_module.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("InnerAccumulator", scope, tree);
  ASSERT_TRUE(ret);

  EXPECT_EQ(strenv.mStrideEnv.TheModule->getFunction("RootDomain_process"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("InnerAccumulator"), nullptr);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("InnerAccumulator");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  struct InnerState {
    int32_t Acc{10};
  };

  auto *Entry =
      EntrySym->toPtr<int32_t (*)(int32_t *, int32_t *, InnerState *)>();
  ASSERT_NE(Entry, nullptr);

  InnerState state{10};
  int32_t in1 = 5;
  int32_t out1 = 0;
  Entry(&out1, &in1, &state);
  EXPECT_EQ(out1, 15);
  EXPECT_EQ(state.Acc, 15);

  int32_t in2 = 8;
  int32_t out2 = 0;
  Entry(&out2, &in2, &state);
  EXPECT_EQ(out2, 23);
  EXPECT_EQ(state.Acc, 23);
}

TEST(JITNestedFunctionTest, StandaloneStatefulModuleInModule) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_module.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("OuterModule", scope, tree);
  ASSERT_TRUE(ret);

  EXPECT_EQ(strenv.mStrideEnv.TheModule->getFunction("RootDomain_process"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("OuterModule"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("InnerAccumulator"), nullptr);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("OuterModule");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  struct InnerState {
    int32_t Acc{10};
  };
  struct OuterState {
    InnerState inner;
  };

  auto *Entry =
      EntrySym->toPtr<int32_t (*)(int32_t *, int32_t *, OuterState *)>();
  ASSERT_NE(Entry, nullptr);

  OuterState state;
  state.inner.Acc = 10;
  int32_t in1 = 5;
  int32_t out1 = 0;
  Entry(&out1, &in1, &state);
  EXPECT_EQ(out1, 15);
  EXPECT_EQ(state.inner.Acc, 15);

  int32_t in2 = 8;
  int32_t out2 = 0;
  Entry(&out2, &in2, &state);
  EXPECT_EQ(out2, 23);
  EXPECT_EQ(state.inner.Acc, 23);
}

TEST(JITNestedFunctionTest, StandaloneStatefulModuleInReaction) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_reaction.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("TestReaction", scope, tree);
  ASSERT_TRUE(ret);

  EXPECT_EQ(strenv.mStrideEnv.TheModule->getFunction("RootDomain_process"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("TestReaction"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("Counter"), nullptr);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("TestReaction");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  struct CounterState {
    int32_t Count{0};
  };
  struct ReactionState {
    CounterState counter;
  };

  auto *Entry =
      EntrySym->toPtr<int32_t (*)(int32_t *, int32_t *, ReactionState *)>();
  ASSERT_NE(Entry, nullptr);

  ReactionState state;
  state.counter.Count = 0;
  int32_t in1 = 5;
  int32_t out1 = 0;
  Entry(&out1, &in1, &state);
  EXPECT_EQ(out1, 5);
  EXPECT_EQ(state.counter.Count, 5);

  int32_t in2 = 7;
  int32_t out2 = 0;
  Entry(&out2, &in2, &state);
  EXPECT_EQ(out2, 12);
  EXPECT_EQ(state.counter.Count, 12);
}

TEST(JITNestedFunctionTest, StandaloneStatefulModuleInLoop) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_loop.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("TestLoop", scope, tree);
  ASSERT_TRUE(ret);

  EXPECT_EQ(strenv.mStrideEnv.TheModule->getFunction("RootDomain_process"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("TestLoop"), nullptr);
  EXPECT_NE(strenv.mStrideEnv.TheModule->getFunction("Accumulator"), nullptr);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("TestLoop");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  struct AccumulatorState {
    int32_t Total{0};
  };
  struct LoopState {
    AccumulatorState accumulator;
  };

  auto *Entry =
      EntrySym
          ->toPtr<int32_t (*)(int32_t *, int32_t *, LoopState *, int32_t)>();
  ASSERT_NE(Entry, nullptr);

  LoopState state;
  state.accumulator.Total = 0;
  int32_t list1[3] = {1, 2, 3};
  int32_t out1 = 0;
  Entry(&out1, list1, &state, 3);
  EXPECT_EQ(out1, 6);
  EXPECT_EQ(state.accumulator.Total, 6);

  int32_t list2[3] = {10, 20, 30};
  int32_t out2 = 0;
  Entry(&out2, list2, &state, 3);
  EXPECT_EQ(out2, 66);
  EXPECT_EQ(state.accumulator.Total, 66);
}

TEST(JITNestedFunctionTest, StandaloneStatefulOpaqueAllocation) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_module.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("OuterModule", scope, tree);
  ASSERT_TRUE(ret);

  EXPECT_TRUE(strenv.hasState("OuterModule"));
  EXPECT_GT(strenv.getStateSize("OuterModule"), 0u);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  llvm::Expected<llvm::orc::ExecutorAddr> EntrySym =
      strenv.getFunction("OuterModule");
  ASSERT_TRUE(static_cast<bool>(EntrySym));

  // Users do not need to define InnerState or OuterState!
  void *state = strenv.allocateState("OuterModule");
  ASSERT_NE(state, nullptr);

  auto *Entry = EntrySym->toPtr<int32_t (*)(int32_t *, int32_t *, void *)>();
  ASSERT_NE(Entry, nullptr);

  int32_t in1 = 5;
  int32_t out1 = 0;
  Entry(&out1, &in1, state);
  EXPECT_EQ(out1, 15);

  int32_t in2 = 8;
  int32_t out2 = 0;
  Entry(&out2, &in2, state);
  EXPECT_EQ(out2, 23);

  strenv.deallocateState(state);
}

TEST(JITNestedFunctionTest, StandaloneGenericInvocation) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_module.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("OuterModule", scope, tree);
  ASSERT_TRUE(ret);

  // Programmatic inspection of arguments
  auto argsInfo = strenv.getFunctionArgs("OuterModule");
  ASSERT_EQ(argsInfo.size(), 3);
  EXPECT_EQ(argsInfo[0].name, "Output");
  EXPECT_EQ(argsInfo[0].role, strd::FunctionArgInfo::Role::Output);
  EXPECT_TRUE(argsInfo[0].isPointer);

  EXPECT_EQ(argsInfo[1].name, "Input");
  EXPECT_EQ(argsInfo[1].role, strd::FunctionArgInfo::Role::Input);
  EXPECT_TRUE(argsInfo[1].isPointer);

  EXPECT_EQ(argsInfo[2].name, "__state");
  EXPECT_EQ(argsInfo[2].role, strd::FunctionArgInfo::Role::State);
  EXPECT_TRUE(argsInfo[2].isPointer);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  void *state = strenv.allocateState("OuterModule");
  ASSERT_NE(state, nullptr);

  int32_t in1 = 5;
  int32_t out1 = 0;
  void *callArgs1[] = {&out1, &in1, state};
  strenv.invoke("OuterModule", callArgs1);
  EXPECT_EQ(out1, 15);

  int32_t in2 = 8;
  int32_t out2 = 0;
  void *callArgs2[] = {&out2, &in2, state};
  strenv.invoke("OuterModule", callArgs2);
  EXPECT_EQ(out2, 23);

  strenv.deallocateState(state);
}

TEST(JITNestedFunctionTest, StandaloneLoopGenericInvocation) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_loop.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("TestLoop", scope, tree);
  ASSERT_TRUE(ret);

  auto argsInfo = strenv.getFunctionArgs("TestLoop");
  ASSERT_EQ(argsInfo.size(), 4);
  EXPECT_EQ(argsInfo[0].role, strd::FunctionArgInfo::Role::Output);
  EXPECT_EQ(argsInfo[1].role, strd::FunctionArgInfo::Role::Input);
  EXPECT_EQ(argsInfo[2].role, strd::FunctionArgInfo::Role::State);
  EXPECT_EQ(argsInfo[3].role, strd::FunctionArgInfo::Role::MemberAccess);
  EXPECT_FALSE(argsInfo[3].isPointer);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  void *state = strenv.allocateState("TestLoop");
  ASSERT_NE(state, nullptr);

  int32_t list1[3] = {1, 2, 3};
  int32_t out1 = 0;
  int32_t size = 3;
  void *callArgs1[] = {&out1, list1, state, &size};
  strenv.invoke("TestLoop", callArgs1);
  EXPECT_EQ(out1, 6);

  int32_t list2[3] = {10, 20, 30};
  int32_t out2 = 0;
  void *callArgs2[] = {&out2, list2, state, &size};
  strenv.invoke("TestLoop", callArgs2);
  EXPECT_EQ(out2, 66);

  strenv.deallocateState(state);
}

TEST(JITNestedFunctionTest, StandaloneArgumentQueries) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_loop.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("TestLoop", scope, tree);
  ASSERT_TRUE(ret);

  // Total count
  EXPECT_EQ(strenv.getFunctionArgCount("TestLoop"), 4u);

  // Query by index
  auto arg0 = strenv.getFunctionArg("TestLoop", 0);
  ASSERT_TRUE(arg0.has_value());
  EXPECT_EQ(arg0->name, "Output");
  EXPECT_EQ(arg0->role, strd::FunctionArgInfo::Role::Output);
  EXPECT_EQ(arg0->type, strd::DataType::INT32);
  EXPECT_EQ(arg0->elementSize, 4u);
  EXPECT_TRUE(arg0->isPointer);

  // Query by name
  auto argInput = strenv.getFunctionArg("TestLoop", "Input");
  ASSERT_TRUE(argInput.has_value());
  EXPECT_EQ(argInput->role, strd::FunctionArgInfo::Role::Input);
  EXPECT_EQ(argInput->type, strd::DataType::INT32);
  EXPECT_EQ(argInput->elementSize, 4u);
  EXPECT_TRUE(argInput->isPointer);

  auto argNonExistent = strenv.getFunctionArg("TestLoop", "NonExistent");
  EXPECT_FALSE(argNonExistent.has_value());

  // Query index by name
  EXPECT_EQ(strenv.getFunctionArgIndex("TestLoop", "Output"), 0);
  EXPECT_EQ(strenv.getFunctionArgIndex("TestLoop", "Input"), 1);
  EXPECT_EQ(strenv.getFunctionArgIndex("TestLoop", "__state"), 2);
  EXPECT_EQ(strenv.getFunctionArgIndex("TestLoop", "InputPort_size"), 3);
  EXPECT_EQ(strenv.getFunctionArgIndex("TestLoop", "NonExistent"), -1);

  // Verify full ordered list
  auto args = strenv.getFunctionArgs("TestLoop");
  ASSERT_EQ(args.size(), 4u);
  EXPECT_EQ(args[0].name, "Output");
  EXPECT_EQ(args[0].role, strd::FunctionArgInfo::Role::Output);
  EXPECT_EQ(args[0].type, strd::DataType::INT32);
  EXPECT_TRUE(args[0].isPointer);

  EXPECT_EQ(args[1].name, "Input");
  EXPECT_EQ(args[1].role, strd::FunctionArgInfo::Role::Input);
  EXPECT_EQ(args[1].type, strd::DataType::INT32);
  EXPECT_TRUE(args[1].isPointer);

  EXPECT_EQ(args[2].name, "__state");
  EXPECT_EQ(args[2].role, strd::FunctionArgInfo::Role::State);
  EXPECT_EQ(args[2].type, strd::DataType::STATE);
  EXPECT_GT(args[2].elementSize, 0u);
  EXPECT_TRUE(args[2].isPointer);

  EXPECT_EQ(args[3].name, "InputPort_size");
  EXPECT_EQ(args[3].role, strd::FunctionArgInfo::Role::MemberAccess);
  EXPECT_EQ(args[3].type, strd::DataType::INT32);
  EXPECT_FALSE(args[3].isPointer);
}

TEST(JITNestedFunctionTest, StandaloneInvokerParameterList) {
  strd::StrideEnvironment strenv;

  auto tree = strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR
                                   "module_state_in_loop.stride");
  ASSERT_TRUE(tree);
  strenv.prepareTree(tree);

  strd::ScopeStack scope;
  auto ret = strenv.generateStandaloneFunction("TestLoop", scope, tree);
  ASSERT_TRUE(ret);

  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  void *state = strenv.allocateState("TestLoop");
  ASSERT_NE(state, nullptr);

  // Create parameter list helper
  auto params = strenv.createInvokerParamList("TestLoop");
  EXPECT_EQ(params.size(), 4u);
  EXPECT_FALSE(params.isComplete());

  int32_t list1[3] = {1, 2, 3};
  int32_t out1 = 0;
  int32_t size = 3;

  // Populate parameter list by name
  EXPECT_TRUE(params.setArg("Output", &out1));
  EXPECT_TRUE(params.setArrayArg("Input", list1, size));
  EXPECT_TRUE(params.setState(state));

  EXPECT_TRUE(params.isComplete());

  // Invoke dynamically via InvokerParameterList
  int32_t retCode = strenv.invoke("TestLoop", params);
  EXPECT_EQ(retCode, 0);
  EXPECT_EQ(out1, 6);

  // Re-use parameter list with new input
  int32_t list2[3] = {10, 20, 30};
  int32_t out2 = 0;
  EXPECT_TRUE(params.setArg("Output", &out2));
  EXPECT_TRUE(params.setArrayArg("Input", list2, 3));

  retCode = strenv.invoke("TestLoop", params);
  EXPECT_EQ(retCode, 0);
  EXPECT_EQ(out2, 66); // Cumulative accumulation with state

  strenv.deallocateState(state);
}

TEST(JITNestedFunctionTest, SameNamedReactionsInDifferentModules) {
  // AddOne and AddTen both declare a reaction Step. Each call must run its
  // own module's Step, not the one generated first.
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                                "same_named_reactions.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.setStateVar(statePtr.get(), "In", 5.0, std::nullopt, "RootDomain");
  strenv.invoke("RootDomain_process", args);
  auto outA = strenv.getStateVar<double>(statePtr.get(), "OutA", std::nullopt,
                                         "RootDomain");
  auto outB = strenv.getStateVar<double>(statePtr.get(), "OutB", std::nullopt,
                                         "RootDomain");
  ASSERT_TRUE(outA.has_value());
  ASSERT_TRUE(outB.has_value());
  EXPECT_DOUBLE_EQ(*outA, 6.0);
  EXPECT_DOUBLE_EQ(*outB, 15.0);
}

TEST(JITNestedFunctionTest, CallsInsideStreamMembers) {
  strd::StrideEnvironment strenv;
  ASSERT_TRUE(
      strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "nested_calls.stride"));
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  auto real = [&](const char *name) {
    return strenv
        .getStateVar<double>(statePtr.get(), name, std::nullopt, "RootDomain")
        .value_or(-1.0);
  };
  auto integer = [&](const char *name) {
    return strenv.getStateVar(statePtr.get(), name, std::nullopt, "RootDomain")
        .value_or(-1);
  };

  const int wrapped[] = {1, 2, 3, 1, 2};
  for (int tick = 0; tick < 5; ++tick) {
    strenv.invoke("RootDomain_process", args);
    EXPECT_DOUBLE_EQ(real("InExpression"), 9.0);
    EXPECT_DOUBLE_EQ(real("InList"), 7.0);
    EXPECT_DOUBLE_EQ(real("InProperty"), 30.0);
    EXPECT_DOUBLE_EQ(real("InNestedProperty"), 60.0);
    EXPECT_DOUBLE_EQ(real("InModule"), 3.5);
    // The call keeps its state between ticks
    EXPECT_EQ(integer("Counted"), 10 * (tick + 1));
    EXPECT_EQ(integer("SensorRead"), 6);
    EXPECT_DOUBLE_EQ(real("AfterInstruction"), 3.0);
    EXPECT_EQ(integer("AfterExternal"), 10);
    EXPECT_DOUBLE_EQ(real("WholeArray"), 4.0);
    EXPECT_DOUBLE_EQ(real("WholeArrayChained"), 2.0);
    EXPECT_EQ(integer("Wrapped"), wrapped[tick]) << "tick " << tick;
  }
}

namespace {

// A program whose RootDomain takes In and gives Out, run one tick at a time.
// Both are Real: single values, or arrays when a tick has several.
struct RootProgram {
  strd::StrideEnvironment env;
  std::shared_ptr<void> state;
  bool compiled{false};

  explicit RootProgram(const std::string &fixture) {
    compiled = env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR + fixture) &&
               env.compileInMemory();
    if (compiled) {
      state = env.allocateSharedState("RootDomain");
      compiled = state != nullptr;
    }
  }

  std::vector<double> tick(const std::vector<double> &in, int numOut) {
    for (size_t i = 0; i < in.size(); ++i) {
      EXPECT_TRUE(env.setStateVar(state.get(), "In", in[i],
                                  index(int(i), int(in.size())),
                                  "RootDomain"));
    }
    void *args[] = {state.get()};
    env.invoke("RootDomain_process", args);
    std::vector<double> out;
    for (int i = 0; i < numOut; ++i) {
      auto value = env.getStateVar<double>(state.get(), "Out",
                                           index(i, numOut), "RootDomain");
      EXPECT_TRUE(value.has_value());
      out.push_back(value.value_or(std::nan("")));
    }
    return out;
  }

private:
  static std::optional<int> index(int i, int size) {
    return size > 1 ? std::optional<int>(i) : std::nullopt;
  }
};

} // namespace

// A module call is an operand of an expression
TEST(JITNestedFunctionTest, ModuleCallInExpression) {
  RootProgram program("module_call_in_expression.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({}, 1), (std::vector<double>{1.5}));
  EXPECT_EQ(program.tick({}, 1), (std::vector<double>{2.5}));
}

// A module call is a member of a list
TEST(JITNestedFunctionTest, ModuleCallInList) {
  RootProgram program("module_call_in_list.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({}, 1), (std::vector<double>{10.5}));
  EXPECT_EQ(program.tick({}, 1), (std::vector<double>{20.5}));
}

// A list given to a single-value property makes one call per member
TEST(JITNestedFunctionTest, PropertyListExpansion) {
  RootProgram program("module_property_list_expansion.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({}, 2), (std::vector<double>{3, 5}));
}

// A call per element of an array, each with its own element of the output
TEST(JITNestedFunctionTest, ModulePerArrayElement) {
  RootProgram program("module_per_array_element.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({3, 5}, 2), (std::vector<double>{6, 10}));
}

// Lists of variables, whole arrays and expressions fill an array, and are read
// before it is written
TEST(JITNestedFunctionTest, ListToArray) {
  RootProgram program("list_to_array.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({3, 5}, 8),
            (std::vector<double>{5, 3, 3, 5, 9, 7, 3.5, 2}));
}

// A trigger and a switch reset a module's state, whatever its entities are
// called and without a declared type
TEST(JITNestedFunctionTest, ModuleResetSwitch) {
  RootProgram program("module_reset_switch.stride");
  ASSERT_TRUE(program.compiled);
  for (int i = 0; i < 7; ++i) {
    const double expected = 1 + i % 3;
    EXPECT_EQ(program.tick({}, 2), (std::vector<double>{expected, expected}))
        << "tick " << i;
  }
}

// A comparison feeds a module's trigger input
TEST(JITNestedFunctionTest, ComparisonToModuleTrigger) {
  RootProgram program("comparison_to_module_trigger.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({1}, 1), (std::vector<double>{7}));
  EXPECT_EQ(program.tick({-1}, 1), (std::vector<double>{5}));
}

// A comparison of a module's array input triggers an inline reaction
TEST(JITNestedFunctionTest, ArrayComparisonToReaction) {
  RootProgram program("comparison_of_array_to_reaction.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({5, 2}, 1), (std::vector<double>{2}));
  EXPECT_EQ(program.tick({1, 2}, 1), (std::vector<double>{1}));
}

// A property takes a constant, or a constant array, by name
TEST(JITNestedFunctionTest, ConstantPropertiesByName) {
  RootProgram program("module_constant_properties.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({2}, 2),
            (std::vector<double>{(2.0 + 1.0) * 3.0 + 0.8, (2.0 + 1.0) * 3.0 + 0.8}));
}

// Every call of a module that holds a reaction has its own state
TEST(JITNestedFunctionTest, CallsOfModuleWithReaction) {
  RootProgram program("module_with_reaction_calls.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({1, 1}, 3), (std::vector<double>{1, 1, 1}));
  EXPECT_EQ(program.tick({1, 0}, 3), (std::vector<double>{2, 1, 2}));
  EXPECT_EQ(program.tick({1, 1}, 3), (std::vector<double>{3, 2, 3}));
}

// A module gives a second output through a propertyOutputPort
TEST(JITNestedFunctionTest, ModulePropertyOutput) {
  RootProgram program("module_property_output.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({4}, 2), (std::vector<double>{6, 4}));
  EXPECT_EQ(program.tick({-1}, 2), (std::vector<double>{1, -1}));
}

// A reaction in a module reads its own port's rate
TEST(JITNestedFunctionTest, ReactionPortRate) {
  RootProgram program("reaction_port_rate.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({1}, 1), (std::vector<double>{10}));
  EXPECT_EQ(program.tick({2}, 1), (std::vector<double>{20}));
}

// The same, with a port name the module doesn't have
TEST(JITNestedFunctionTest, ReactionPortRateOwnName) {
  RootProgram program("reaction_port_rate_own_name.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({1}, 1), (std::vector<double>{10}));
  EXPECT_EQ(program.tick({2}, 1), (std::vector<double>{20}));
}

// Two calls of a module whose reaction updates its counter count on their own
TEST(JITNestedFunctionTest, ModuleReactionCounterCalls) {
  RootProgram program("module_reaction_counter_calls.stride");
  ASSERT_TRUE(program.compiled);
  EXPECT_EQ(program.tick({0}, 2), (std::vector<double>{1, 1}));
  EXPECT_EQ(program.tick({0}, 2), (std::vector<double>{2, 2}));
}
