#include "gtest/gtest.h"
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>

#include "stride/stridejit/stride_status.h"
#include "stride/stridejit/stridecompiler.hpp"
#include "stride/stridejit/strideenvironment.hpp"
#include "stride/stridejit/strideruntime_string.h"

using namespace strd;

namespace {
std::string writeTempStride(const std::string &name,
                            const std::string &source) {
  std::ofstream out(name);
  out << source;
  return name;
}
} // namespace

TEST(JITBoundsTest, DynamicReadAndWriteBoundsEnforcement) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_rw.stride",
      R"(
use Desktop version 1.0

signal GuardBefore { default: 111 type: Int domain: RootDomain }
signal Arr[4] { default: [10, 20, 30, 40] type: Int domain: RootDomain }
signal GuardAfter { default: 222 type: Int domain: RootDomain }
switch Flags[4] { default: [on, off, on, on] domain: RootDomain }
signal ReadIdx { default: 0 type: Int domain: RootDomain }
signal WriteIdx { default: 0 type: Int domain: RootDomain }
signal WriteVal { default: 0 type: Int domain: RootDomain }
signal ReadOut { default: 999 type: Int domain: RootDomain }
switch FlagOut { default: on domain: RootDomain }

Arr[ReadIdx] >> ReadOut;
Flags[ReadIdx] >> FlagOut;
WriteVal >> Arr[WriteIdx];
)");

  StrideEnvironment strenv;
  ASSERT_TRUE(strenv.isBoundsChecking());
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *state = statePtr.get();
  const std::string dom = "RootDomain";
  void *args[] = {state};

  strenv.invoke("RootDomain_init", args);

  // In-bounds read and write
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "ReadIdx", 2, std::nullopt, dom));
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "WriteIdx", 1, std::nullopt, dom));
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "WriteVal", 77, std::nullopt, dom));
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "ReadOut", std::nullopt, dom).value_or(-1), 30);
  EXPECT_TRUE(strenv.getStateVar<bool>(state, "FlagOut", std::nullopt, dom).value_or(false));
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Arr", 1, dom).value_or(-1), 77);
  EXPECT_EQ(strenv.getStateVar<uint8_t>(state, "RootDomain_status", std::nullopt, dom).value_or(0xFF),
            STRIDE_STATUS_OK);

  // Positive overflow read and write (idx == 4 and idx == 100)
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "ReadIdx", 4, std::nullopt, dom));
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "WriteIdx", 100, std::nullopt, dom));
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "WriteVal", 555, std::nullopt, dom));
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "ReadOut", std::nullopt, dom).value_or(-1), 0);
  EXPECT_FALSE(strenv.getStateVar<bool>(state, "FlagOut", std::nullopt, dom).value_or(true));
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "GuardBefore", std::nullopt, dom).value_or(-1), 111);
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "GuardAfter", std::nullopt, dom).value_or(-1), 222);
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Arr", 0, dom).value_or(-1), 10);
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Arr", 1, dom).value_or(-1), 77);
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Arr", 2, dom).value_or(-1), 30);
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Arr", 3, dom).value_or(-1), 40);
  EXPECT_NE(strenv.getStateVar<uint8_t>(state, "RootDomain_status", std::nullopt, dom).value_or(0) &
                STRIDE_STATUS_OUT_OF_RANGE,
            0);

  // Clear status and test negative runtime underflow (-1 and -5)
  ASSERT_TRUE(strenv.setStateVar<uint8_t>(state, "RootDomain_status", 0, std::nullopt, dom));
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "ReadIdx", -1, std::nullopt, dom));
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "WriteIdx", -5, std::nullopt, dom));
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "WriteVal", 888, std::nullopt, dom));
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "ReadOut", std::nullopt, dom).value_or(-1), 0);
  EXPECT_FALSE(strenv.getStateVar<bool>(state, "FlagOut", std::nullopt, dom).value_or(true));
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "GuardBefore", std::nullopt, dom).value_or(-1), 111);
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "GuardAfter", std::nullopt, dom).value_or(-1), 222);
  EXPECT_NE(strenv.getStateVar<uint8_t>(state, "RootDomain_status", std::nullopt, dom).value_or(0) &
                STRIDE_STATUS_OUT_OF_RANGE,
            0);
}

TEST(JITBoundsTest, DebugBuildLogsOutOfRangeStatus) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_debug_log.stride",
      R"(
use Desktop version 1.0

signal Arr[4] { default: [1, 2, 3, 4] type: Int domain: RootDomain }
signal Idx { default: 0 type: Int domain: RootDomain }
signal Out { default: 0 type: Int domain: RootDomain }

Arr[Idx] >> Out;
)");

  StrideEnvironment strenv;
  strenv.enableDebugInfo(true);
  strenv.setDebugInfoLevel(DebugInfoLevel::Full);
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *state = statePtr.get();
  const std::string dom = "RootDomain";
  void *args[] = {state};

  strenv.invoke("RootDomain_init", args);
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "Idx", 10, std::nullopt, dom));
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  uint32_t total = 0;
  auto log = strenv.getStatusLog(state, dom, &total);
  EXPECT_EQ(total, 1u);
  ASSERT_EQ(log.size(), 1u);
  EXPECT_EQ(log[0].code, STRIDE_STATUS_OUT_OF_RANGE);
}

TEST(JITBoundsTest, UnsignedIndexZeroExtendsCorrectly) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_unsigned.stride",
      R"(
use Desktop version 1.0

signal Big[256] { default: 0 type: Int domain: RootDomain }
signal UIdx { default: 200u8 type: UInt8 domain: RootDomain }
signal Val { default: 42 type: Int domain: RootDomain }
signal ReadBack { default: 0 type: Int domain: RootDomain }

Val >> Big[UIdx];
Big[UIdx] >> ReadBack;
)");

  StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *state = statePtr.get();
  const std::string dom = "RootDomain";
  void *args[] = {state};

  strenv.invoke("RootDomain_init", args);
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "ReadBack", std::nullopt, dom).value_or(-1), 42);
  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Big", 200, dom).value_or(-1), 42);
  EXPECT_EQ(strenv.getStateVar<uint8_t>(state, "RootDomain_status", std::nullopt, dom).value_or(0xFF),
            STRIDE_STATUS_OK);
}

TEST(JITBoundsTest, StringArrayOutOfBoundsWriteSafe) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_string.stride",
      R"(
use Desktop version 1.0

string Names[4] { default: ["a", "b", "c", "d"] domain: RootDomain }
signal Idx { default: 0 type: Int domain: RootDomain }

"updated" >> Names[Idx];
)");

  StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *state = statePtr.get();
  const std::string dom = "RootDomain";
  void *args[] = {state};

  strenv.invoke("RootDomain_init", args);

  // Out-of-bounds write should skip store & commitStringWrite, leaving Names intact
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "Idx", 9, std::nullopt, dom));
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  EXPECT_NE(strenv.getStateVar<uint8_t>(state, "RootDomain_status", std::nullopt, dom).value_or(0) &
                STRIDE_STATUS_OUT_OF_RANGE,
            0);
  EXPECT_EQ(strenv.getStateVar<std::string>(state, "Names", 0, dom).value_or(""), "a");
  EXPECT_EQ(strenv.getStateVar<std::string>(state, "Names", 1, dom).value_or(""), "b");
  EXPECT_EQ(strenv.getStateVar<std::string>(state, "Names", 2, dom).value_or(""), "c");
  EXPECT_EQ(strenv.getStateVar<std::string>(state, "Names", 3, dom).value_or(""), "d");

  // In-bounds write still updates element 2
  ASSERT_TRUE(strenv.setStateVar<uint8_t>(state, "RootDomain_status", 0, std::nullopt, dom));
  ASSERT_TRUE(strenv.setStateVar<int32_t>(state, "Idx", 2, std::nullopt, dom));
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  EXPECT_EQ(strenv.getStateVar<std::string>(state, "Names", 2, dom).value_or(""), "updated");
  EXPECT_EQ(strenv.getStateVar<uint8_t>(state, "RootDomain_status", std::nullopt, dom).value_or(0xFF),
            STRIDE_STATUS_OK);
}

TEST(JITBoundsTest, NoBoundsCheckElidesStatusAndChecks) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_disabled.stride",
      R"(
use Desktop version 1.0

signal Arr[4] { default: [10, 20, 30, 40] type: Int domain: RootDomain }
signal Idx { default: 2 type: Int domain: RootDomain }
signal Out { default: 0 type: Int domain: RootDomain }

Arr[Idx] >> Out;
)");

  StrideEnvironment strenv;
  strenv.setBoundsCheck(false);
  EXPECT_FALSE(strenv.isBoundsChecking());
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *state = statePtr.get();
  const std::string dom = "RootDomain";
  void *args[] = {state};

  strenv.invoke("RootDomain_init", args);
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  EXPECT_EQ(strenv.getStateVar<int32_t>(state, "Out", std::nullopt, dom).value_or(-1), 30);
  // With boundsCheck disabled and no status-reporting calls, no status word is allocated
  EXPECT_FALSE(strenv.getStateVar<uint8_t>(state, "RootDomain_status", std::nullopt, dom).has_value());
}

TEST(JITBoundsTest, ConstantOutOfBoundsRejectedByValidator) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_const_oob.stride",
      R"(
use Desktop version 1.0

signal Arr[4] { default: [10, 20, 30, 40] type: Int domain: RootDomain }
signal Out { default: 0 type: Int domain: RootDomain }

Arr[4] >> Out;
)");

  StrideEnvironment strenv;
  EXPECT_FALSE(strenv.generateIr(path));
  std::remove(path.c_str());
}

namespace {
// Runs RootDomain_process with Idx set to `index`; returns Out and whether
// the domain's status reports an out-of-range index
struct LocalArrayRun {
  int32_t out;
  bool outOfRange;
};

LocalArrayRun runWithIndex(StrideEnvironment &strenv, void *state,
                           int32_t index) {
  const std::string dom = "RootDomain";
  void *args[] = {state};
  EXPECT_TRUE(strenv.setStateVar<uint8_t>(state, "RootDomain_status", 0,
                                          std::nullopt, dom));
  EXPECT_TRUE(
      strenv.setStateVar<int32_t>(state, "Idx", index, std::nullopt, dom));
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);
  return {strenv.getStateVar<int32_t>(state, "Out", std::nullopt, dom)
              .value_or(-1),
          (strenv.getStateVar<uint8_t>(state, "RootDomain_status",
                                       std::nullopt, dom)
               .value_or(0) &
           STRIDE_STATUS_OUT_OF_RANGE) != 0};
}
} // namespace

// A loop's local arrays live on the stack: an index out of range must not
// read or write past them. Hearthlands' MeasureTrackRuns wrote a zero byte
// over a saved register this way, and crashed later.
TEST(JITBoundsTest, LoopLocalArrayIndexIsChecked) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_loop_local.stride",
      R"(
use Desktop version 1.0

signal Idx { default: 0 type: Int domain: RootDomain }
signal Out { default: -1 type: Int domain: RootDomain }

loop WriteScratch {
    ports: [
        mainInputPort InputPort { entity: Index }
        mainOutputPort OutputPort { entity: Total }
    ]
    entities: [
        signal Index { type: Int }
        signal Total { default: 0 type: Int reset: Reset }
        signal Scratch[4] { type: Int }
        switch Done { default: off }
        trigger Reset {}
    ]
    onExecution: Reset
    terminateWhen: Done
    streams: [
        1234 >> Scratch[Index];
        Scratch[Index] >> Total;
        on >> Done;
    ]
}

Idx >> WriteScratch() >> Out;
)");

  StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);

  auto inRange = runWithIndex(strenv, statePtr.get(), 3);
  EXPECT_EQ(inRange.out, 1234);
  EXPECT_FALSE(inRange.outOfRange);

  for (int32_t index : {4, 100, -1, -5}) {
    SCOPED_TRACE(index);
    auto outside = runWithIndex(strenv, statePtr.get(), index);
    EXPECT_EQ(outside.out, 0);
    EXPECT_TRUE(outside.outOfRange);
  }
}

// A module keeps its arrays in its state, and they are checked there too
TEST(JITBoundsTest, ModuleLocalArrayIndexIsChecked) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_module_local.stride",
      R"(
use Desktop version 1.0

signal Idx { default: 0 type: Int domain: RootDomain }
signal Out { default: -1 type: Int domain: RootDomain }

module WriteLocal {
    ports: [
        mainInputPort InputPort { entity: Index }
        mainOutputPort OutputPort { entity: Value }
    ]
    entities: [
        signal Index { type: Int }
        signal Value { type: Int }
        signal Local[4] { default: 0 type: Int }
    ]
    streams: [
        1234 >> Local[Index];
        Local[Index] >> Value;
    ]
}

Idx >> WriteLocal() >> Out;
)");

  StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);

  auto inRange = runWithIndex(strenv, statePtr.get(), 2);
  EXPECT_EQ(inRange.out, 1234);
  EXPECT_FALSE(inRange.outOfRange);

  for (int32_t index : {4, 100, -1, -5}) {
    SCOPED_TRACE(index);
    auto outside = runWithIndex(strenv, statePtr.get(), index);
    EXPECT_EQ(outside.out, 0);
    EXPECT_TRUE(outside.outOfRange);
  }
}

// A reaction has no state of its own: its local arrays live on the stack, like
// a loop's
TEST(JITBoundsTest, ReactionLocalArrayIndexIsChecked) {
  const std::string path = writeTempStride(
      "temp_jit_bounds_reaction_local.stride",
      R"(
use Desktop version 1.0

signal Idx { default: 0 type: Int domain: RootDomain }
signal Out { default: -1 type: Int domain: RootDomain }

reaction WriteLocal {
    ports: [
        propertyInputPort IndexPort { name: "index" entity: Index }
        mainOutputPort OutputPort { entity: Value }
    ]
    entities: [
        signal Index { type: Int }
        signal Value { type: Int }
        signal Local[4] { default: 0 type: Int }
    ]
    streams: [
        1234 >> Local[Index];
        Local[Index] >> Value;
    ]
}

on >> WriteLocal(index: Idx) >> Out;
)");

  StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);

  auto inRange = runWithIndex(strenv, statePtr.get(), 1);
  EXPECT_EQ(inRange.out, 1234);
  EXPECT_FALSE(inRange.outOfRange);

  for (int32_t index : {4, 100, -1, -5}) {
    SCOPED_TRACE(index);
    auto outside = runWithIndex(strenv, statePtr.get(), index);
    EXPECT_EQ(outside.out, 0);
    EXPECT_TRUE(outside.outOfRange);
  }
}
