#include "gtest/gtest.h"
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <utility>

#include "stride/stridejit/stride_status.h"
#include "stride/stridejit/stridecompiler.hpp"
#include "stride/stridejit/strideenvironment.hpp"
#include "stride/stridejit/strideruntime_string.h"
#include "stride/utils/logger.h"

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

namespace {
// Runs `source`, whose RootDomain reads Idx, for indices inside and outside
// Arr[4]: Guard, next to it in memory, must never change or be read.
void expectOuterArrayChecked(const std::string &name, const std::string &body,
                             int32_t inRangeOut) {
  const std::string path = writeTempStride(name, R"(
use Desktop version 1.0

signal Guard { default: 222 type: Int domain: RootDomain }
signal Arr[4] { default: [10, 20, 30, 40] type: Int domain: RootDomain }
signal Guard2 { default: 333 type: Int domain: RootDomain }
signal Idx { default: 0 type: Int domain: RootDomain }
signal Out { default: -1 type: Int domain: RootDomain }
)" + body);
  StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());

  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *state = statePtr.get();
  void *args[] = {state};
  strenv.invoke("RootDomain_init", args);
  auto value = [&](const char *name, std::optional<int> index = std::nullopt) {
    return strenv.getStateVar<int32_t>(state, name, index, "RootDomain")
        .value_or(-1);
  };

  auto inRange = runWithIndex(strenv, state, 2);
  EXPECT_EQ(inRange.out, inRangeOut);
  EXPECT_FALSE(inRange.outOfRange);
  const int32_t element2 = value("Arr", 2);

  for (int32_t index : {4, 5, 100, 100000000, -1, -5}) {
    SCOPED_TRACE(index);
    auto outside = runWithIndex(strenv, state, index);
    EXPECT_EQ(outside.out, 0);
    EXPECT_TRUE(outside.outOfRange);
    EXPECT_EQ(value("Guard"), 222);
    EXPECT_EQ(value("Guard2"), 333);
    EXPECT_EQ(value("Arr", 0), 10);
    EXPECT_EQ(value("Arr", 1), 20);
    EXPECT_EQ(value("Arr", 2), element2);
    EXPECT_EQ(value("Arr", 3), 40);
  }
}
} // namespace

// An array declared outside a reaction or a loop reaches it as a pointer, and
// is checked there like anywhere else
TEST(JITBoundsTest, ReactionChecksOuterArrays) {
  expectOuterArrayChecked("temp_jit_bounds_reaction_outer.stride", R"(
reaction Touch {
    streams: [
        99 >> Arr[Idx];
        Arr[Idx] >> Out;
    ]
}
on >> Touch();
)",
                          99);
}

TEST(JITBoundsTest, NestedReactionChecksOuterArrays) {
  expectOuterArrayChecked("temp_jit_bounds_reaction_nested.stride", R"(
reaction Inner {
    streams: [
        99 >> Arr[Idx];
        Arr[Idx] >> Out;
    ]
}
reaction Touch { streams: [ on >> Inner(); ] }
on >> Touch();
)",
                          99);
}

TEST(JITBoundsTest, LoopChecksOuterArrays) {
  expectOuterArrayChecked("temp_jit_bounds_loop_outer.stride", R"(
loop Touch {
    ports: [ mainOutputPort OutputPort { entity: Total } ]
    entities: [
        signal Total { default: 0 type: Int reset: Reset }
        switch Done { default: off }
        trigger Reset {}
    ]
    onExecution: Reset
    terminateWhen: Done
    streams: [
        99 >> Arr[Idx];
        Arr[Idx] >> Total;
        on >> Done;
    ]
}
Touch() >> Out;
)",
                          99);
}

// An array that comes in through a port is as large as what is connected to
// it, or as its declaration says
TEST(JITBoundsTest, ArrayPortsAreChecked) {
  for (const std::string size : {"InputPort.size", "4"}) {
    SCOPED_TRACE(size);
    expectOuterArrayChecked("temp_jit_bounds_loop_port.stride", R"(
loop Pick {
    ports: [
        mainInputPort InputPort { entity: Input }
        mainOutputPort OutputPort { entity: Picked }
        propertyInputPort IndexPort { name: "index" entity: Index }
    ]
    entities: [
        signal Input[)" + size + R"(] { type: Int }
        signal Index { type: Int }
        signal Picked { default: 0 type: Int reset: Reset }
        switch Done { default: off }
        trigger Reset {}
    ]
    onExecution: Reset
    terminateWhen: Done
    streams: [ Input[Index] >> Picked; on >> Done; ]
}
Arr >> Pick(index: Idx) >> Out;
)",
                            30);
    expectOuterArrayChecked("temp_jit_bounds_module_port.stride", R"(
module Pick {
    ports: [
        mainInputPort InputPort { entity: Input }
        mainOutputPort OutputPort { entity: Picked }
        propertyInputPort IndexPort { name: "index" entity: Index }
    ]
    entities: [
        signal Input[)" + size + R"(] { type: Int }
        signal Index { type: Int }
        signal Picked { default: 0 type: Int }
    ]
    streams: [ Input[Index] >> Picked; ]
}
Arr >> Pick(index: Idx) >> Out;
)",
                            30);
  }
}

namespace {
std::string outerSignalProgram(const std::string &domain,
                               const std::string &streams) {
  return R"(
use Desktop version 1.0

signal J { default: 2 type: Int domain: )" + domain + R"( }
signal In { default: 1 type: Int domain: )" + domain + R"( }
signal Result { default: -1 type: Int domain: )" + domain + R"( }

module Id {
    ports: [
        mainInputPort InputPort { entity: Input }
        mainOutputPort OutputPort { entity: Output }
    ]
    entities: [ signal Input { type: Int } signal Output { type: Int } ]
    streams: [ Input >> Output; ]
}

module Pick {
    ports: [
        mainInputPort InputPort { entity: Input }
        mainOutputPort OutputPort { entity: Out }
    ]
    entities: [
        signal Input { type: Int }
        signal Out { default: 0 type: Int }
        signal T[4] { default: [10, 20, 30, 40] type: Int }
    ]
    streams: [
        )" + streams + R"(
    ]
}

In >> Pick() >> Result;
)";
}
} // namespace

// A module can't use a signal declared outside it. As an index it used to
// compile, and read element 0.
TEST(JITBoundsTest, ModuleCantUseOuterSignal) {
  const std::pair<std::string, std::string> cases[] = {
      {"RootDomain", "J >> Out;"},                   // directly
      {"RootDomain", "J + Input >> Out;"},           // in an expression
      {"RootDomain", "T[J] >> Out;"},                // the index of a read
      {"RootDomain", "T[J] + Input >> Out;"},        // ... in an expression
      {"RootDomain", "Input >> T[J]; T[0] >> Out;"}, // the index of a write
      // ... in a list passed to a call
      {"RootDomain", "[T[J], Input] >> Max() >> Out;"},
      // What a call writes to
      {"RootDomain", "Input >> Id() >> J; Input >> Out;"},
      {"RootDomain", "Input >> Id() >> T[J]; T[0] >> Out;"},
      {"PlatformLoopDomain", "J >> Out;"},
      {"PlatformLoopDomain", "T[J] >> Out;"},
  };
  for (const auto &[domain, use] : cases) {
    SCOPED_TRACE(domain + ": " + use);
    const std::string path =
        writeTempStride("temp_jit_bounds_outer_signal.stride",
                        outerSignalProgram(domain, use));
    Logger::clearBuffer(); // main.cpp keeps what is logged
    StrideEnvironment strenv;
    EXPECT_FALSE(strenv.generateIr(path));
    std::remove(path.c_str());
    const std::string errors = Logger::getBufferedOutput();
    // The signal, the line of the use, the module and the fix
    EXPECT_NE(errors.find("Unknown variable name: J, in module Pick"),
              std::string::npos)
        << errors;
    EXPECT_NE(errors.find("temp_jit_bounds_outer_signal.stride:28:"),
              std::string::npos)
        << errors;
    EXPECT_NE(errors.find("through a port"), std::string::npos) << errors;
  }
}

// What a module may use as an index: its ports, its own signals, constants
// (its own and the program's) and, in a loop it calls, the loop's index
TEST(JITBoundsTest, ModuleIndicesInScopeStillWork) {
  const std::string path = writeTempStride("temp_jit_bounds_in_scope.stride",
                                           R"(
use Desktop version 1.0

constant Outer { value: 3 type: Int }
signal In { default: 1 type: Int domain: RootDomain }
signal ByPort { default: -1 type: Int domain: RootDomain }
signal ByOwn { default: -1 type: Int domain: RootDomain }
signal ByConstant { default: -1 type: Int domain: RootDomain }
signal ByOuterConstant { default: -1 type: Int domain: RootDomain }
signal ByLoop { default: -1 type: Int domain: RootDomain }

loop Sum {
    ports: [
        mainInputPort InputPort { entity: Values }
        mainOutputPort OutputPort { entity: Total }
    ]
    entities: [
        signal Values[4] { type: Int }
        signal Total { default: 0 type: Int reset: Reset }
        signal Index { default: 0 type: Int reset: Reset }
        switch Done { default: off }
        trigger Reset {}
    ]
    onExecution: Reset
    terminateWhen: Done
    streams: [
        Total + Values[Index] >> Total;
        Index + 1 >> Index;
        [Index, 4] >> Equal() >> Done;
    ]
}

module Pick {
    ports: [
        mainInputPort InputPort { entity: Input }
        mainOutputPort OutputPort { entity: Out }
        propertyOutputPort OwnPort { name: "own" entity: OwnOut }
        propertyOutputPort ConstantPort { name: "constant" entity: ConstantOut }
        propertyOutputPort OuterPort { name: "outer" entity: OuterOut }
        propertyOutputPort LoopPort { name: "looped" entity: LoopOut }
    ]
    entities: [
        signal Input { type: Int }
        signal Out { default: 0 type: Int }
        signal OwnOut { default: 0 type: Int }
        signal ConstantOut { default: 0 type: Int }
        signal OuterOut { default: 0 type: Int }
        signal LoopOut { default: 0 type: Int }
        signal Own { default: 2 type: Int }
        constant Inner { value: 0 type: Int }
        signal T[4] { default: [10, 20, 30, 40] type: Int }
    ]
    streams: [
        T[Input] >> Out;
        T[Own] >> OwnOut;
        T[Inner] >> ConstantOut;
        T[Outer] >> OuterOut;
        T >> Sum() >> LoopOut;
    ]
}

In >> Pick(own: ByOwn constant: ByConstant outer: ByOuterConstant
           looped: ByLoop) >> ByPort;
)");

  StrideEnvironment strenv;
  ASSERT_TRUE(strenv.generateIr(path));
  std::remove(path.c_str());
  ASSERT_TRUE(strenv.compileInMemory());
  auto statePtr = strenv.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  strenv.invoke("RootDomain_init", args);
  EXPECT_EQ(strenv.invoke("RootDomain_process", args), 0);

  auto value = [&](const std::string &name) {
    return strenv
        .getStateVar<int32_t>(statePtr.get(), name, std::nullopt, "RootDomain")
        .value_or(-1);
  };
  EXPECT_EQ(value("ByPort"), 20);
  EXPECT_EQ(value("ByOwn"), 30);
  EXPECT_EQ(value("ByConstant"), 10);
  EXPECT_EQ(value("ByOuterConstant"), 40);
  EXPECT_EQ(value("ByLoop"), 100);
}
