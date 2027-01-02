#include "gtest/gtest.h"

#include "stride/stridejit/strideenvironment.hpp"

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

namespace {

class SequencerFixture {
public:
  ~SequencerFixture() {
    if (!m_tempPath.empty()) {
      std::error_code ec;
      std::filesystem::remove(m_tempPath, ec);
    }
  }

  bool compileSource(const std::string &name, const std::string &source,
                     const std::string &domainName = "SeqDom") {
    m_domainName = domainName;
    m_tempPath = (std::filesystem::temp_directory_path() /
                  ("stride_test_" + name + ".stride"))
                     .string();
    {
      std::ofstream out(m_tempPath, std::ios::binary);
      out << source;
    }
    if (!env.generateIr(m_tempPath)) {
      return false;
    }
    if (!env.compileInMemory()) {
      return false;
    }
    // A child domain (the framework's timer domain is RootDomain's) keeps
    // its signals in globals and has no state block
    if (env.getStateAllocSize(m_domainName) > 0) {
      state = env.allocateSharedState(m_domainName);
      if (!state) {
        return false;
      }
    }
    invoke(m_domainName + "_init");
    return true;
  }

  template <typename T> void set(const std::string &name, T value) {
    if (!state) {
      T *global = env.getGlobal<T>(name);
      ASSERT_NE(global, nullptr) << "No global " << name;
      *global = value;
      return;
    }
    EXPECT_TRUE(env.setStateVar<T>(state.get(), name, value, std::nullopt,
                                   m_domainName))
        << "No state variable " << name;
  }

  template <typename T> T get(const std::string &name) {
    if (!state) {
      T *global = env.getGlobal<T>(name);
      EXPECT_NE(global, nullptr) << "No global " << name;
      return global ? *global : T{};
    }
    auto value =
        env.getStateVar<T>(state.get(), name, std::nullopt, m_domainName);
    EXPECT_TRUE(value.has_value()) << "No state variable " << name;
    return value.value_or(T{});
  }

  void process() { invoke(m_domainName + "_process"); }

  strd::StrideEnvironment env;
  std::shared_ptr<void> state;

private:
  void invoke(const std::string &fnName) {
    void *args[] = {state.get()};
    env.invoke(fnName, args);
  }

  std::string m_domainName;
  std::string m_tempPath;
};

TEST(JitSequencerTest, SecondsBasic) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
    ]
    domainFunctionCode: ''
}

constant Times[2] { value: [0.0, 0.02] type: Real }
constant Vals[2]  { value: [10, 20] type: Int }

sequencer BasicSeq {
    domain: SeqDom
    times: Times
    parameters: [Vals]
    onEvent: [
        BasicSeq.params[0] >> OutVal;
    ]
}
)";
  ASSERT_TRUE(fix.compileSource("seconds_basic", src));
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 10);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 10);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 20);
}

TEST(JitSequencerTest, DeltaTimingBurstAndMultiParameters) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    outputs: [
        signal LastNote { domain: SeqDom type: Int default: 0 }
        signal LastVel { domain: SeqDom type: Real default: 0.0 }
        signal EventCount { domain: SeqDom type: Int default: 0 }
        switch IsRunning { domain: SeqDom default: off }
        switch WasDone { domain: SeqDom default: off }
    ]
    domainFunctionCode: ''
}

constant EventTimes[4] { value: [0.0, 0.02, 0.0, 0.03] type: Real }
constant Notes[4]      { value: [60, 64, 67, 72] type: Int }
constant Velocities[4] { value: [0.5, 0.8, 0.9, 0.25] type: Real }

module CombineNote {
    ports: [
        mainInputPort InPort { entity: In }
        mainOutputPort OutPort { entity: Out }
    ]
    entities: [
        signal In[2] { domain: OutPort.domain type: Real }
        signal Out { domain: OutPort.domain type: Real }
    ]
    streams: [
        In[0] + In[1] >> Out;
    ]
}

signal Combined { domain: SeqDom type: Real default: 0.0 }

sequencer MidiSeq {
    domain: SeqDom
    times: EventTimes
    parameters: [Notes, Velocities]
    timeMode: Sequencer::Delta
    timeUnit: Sequencer::Seconds
    backend: Sequencer::Tick
    autoStart: on
    onEvent: [
        MidiSeq.params[0] >> LastNote;
        MidiSeq.params[1] >> LastVel;
        MidiSeq.params >> CombineNote() >> Combined;
        EventCount + 1 >> EventCount;
    ]
}

MidiSeq.running >> IsRunning;
MidiSeq.done >> reaction { on >> WasDone; };
)";

  ASSERT_TRUE(fix.compileSource("delta_burst", src));

  // Tick 0: t=0.0 fires event 0
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("EventCount"), 1);
  EXPECT_EQ(fix.get<int32_t>("LastNote"), 60);
  EXPECT_NEAR(fix.get<double>("LastVel"), 0.5, 1e-6);
  EXPECT_TRUE(fix.get<bool>("IsRunning"));
  EXPECT_FALSE(fix.get<bool>("WasDone"));

  // Tick 1: t=0.01 < 0.02, no event
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("EventCount"), 1);

  // Tick 2: t=0.02 fires events 1 AND 2 (delta=0.0 burst)
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("EventCount"), 3);
  EXPECT_EQ(fix.get<int32_t>("LastNote"), 67);
  EXPECT_NEAR(fix.get<double>("LastVel"), 0.9, 1e-6);

  // Ticks 3 & 4: waiting for 0.03s
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("EventCount"), 3);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("EventCount"), 3);

  // Tick 5: t=0.05 fires event 3 and finishes
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("EventCount"), 4);
  EXPECT_EQ(fix.get<int32_t>("LastNote"), 72);
  EXPECT_NEAR(fix.get<double>("LastVel"), 0.25, 1e-6);
  EXPECT_FALSE(fix.get<bool>("IsRunning"));
  EXPECT_TRUE(fix.get<bool>("WasDone"));
}

TEST(JitSequencerTest, TicksModeAbsoluteLoopInUnratedDomain) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: -1
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
        signal FireCount { domain: SeqDom type: Int default: 0 }
    ]
    domainFunctionCode: ''
}

constant TickTimes[3] { value: [0, 2, 4] type: Int }
constant Values[3]    { value: [10, 20, 30] type: Int }

sequencer TickSeq {
    domain: SeqDom
    times: TickTimes
    parameters: [Values]
    timeMode: Sequencer::Absolute
    timeUnit: Sequencer::Ticks
    loopTime: Sequencer::LoopAuto
    onEvent: [
        TickSeq.params[0] >> OutVal;
        FireCount + 1 >> FireCount;
    ]
}
)";

  ASSERT_TRUE(fix.compileSource("ticks_abs_loop", src));

  // Tick 0: fires index 0 (t=0)
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 1);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 10);

  // Tick 1: no event
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 1);

  // Tick 2: fires index 1 (t=2)
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 2);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 20);

  // Tick 3: no event
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 2);

  // Tick 4: fires index 2 (t=4), wraps back to 0
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 3);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 30);

  // Tick 5: wrapped to index 0 (t=0), fires immediately on next cycle
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 4);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 10);
}

TEST(JitSequencerTest, ControlsAndDebugTelemetry) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    inputs: [
        switch StartSig { domain: SeqDom default: off }
        switch StopSig { domain: SeqDom default: off }
        switch ResetSig { domain: SeqDom default: off }
    ]
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
        signal MaxErr { domain: SeqDom type: Real default: 0.0 }
        switch Running { domain: SeqDom default: off }
    ]
    domainFunctionCode: ''
}

constant Times[2] { value: [0.015, 0.01] type: Real }
constant Vals[2]  { value: [100, 200] type: Int }

sequencer CtrlSeq {
    domain: SeqDom
    times: Times
    parameters: [Vals]
    autoStart: off
    start: StartSig
    stop: StopSig
    reset: ResetSig
    telemetry: on
    onEvent: [
        CtrlSeq.params[0] >> OutVal;
    ]
}

CtrlSeq.running >> Running;
CtrlSeq.maxTimingError >> MaxErr;
)";

  ASSERT_TRUE(fix.compileSource("controls_telemetry", src));

  // Initially stopped
  fix.process();
  EXPECT_FALSE(fix.get<bool>("Running"));
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 0);

  // Start
  fix.set<bool>("StartSig", true);
  fix.process();
  fix.set<bool>("StartSig", false);
  EXPECT_TRUE(fix.get<bool>("Running"));
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 0); // t=0.015 not reached yet (elapsed=0.0 -> 0.01)

  // Tick 2: elapsed=0.01 < 0.015 -> 0.02
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 0);

  // Tick 3: elapsed=0.02 >= 0.015 -> fires event 0 with timingError=0.005!
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 100);
  EXPECT_NEAR(fix.get<double>("MaxErr"), 0.005, 1e-5);
}

TEST(JitSequencerTest, TimerBackendDefaultsToPlatformTimerDomain) {
  SequencerFixture fix;
  const std::string src = R"(
constant Times[2] { value: [0.0, 0.002] type: Real }
constant Vals[2]  { value: [42, 84] type: Int }
signal TimerOut { domain: PlatformTimerDomain type: Int default: 0 }

sequencer TimerSeq {
    times: Times
    parameters: [Vals]
    backend: Sequencer::Timer
    onEvent: [
        TimerSeq.params[0] >> TimerOut;
    ]
}
)";
  ASSERT_TRUE(fix.compileSource("timer_default_domain", src, "DesktopTimerDomain"));
  fix.process(); // t=0.000 -> 42
  EXPECT_EQ(fix.get<int32_t>("TimerOut"), 42);
  fix.process(); // t=0.001
  EXPECT_EQ(fix.get<int32_t>("TimerOut"), 42);
  fix.process(); // t=0.002 -> 84
  EXPECT_EQ(fix.get<int32_t>("TimerOut"), 84);
}

// Which domain that is, is the sequencer's timerDomain: its name means nothing
// to the compiler
TEST(JitSequencerTest, TimerBackendRunsInItsTimerDomain) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition OwnTimer {
    framework: _DesktopFramework
    rate: 1000
    inputs: []
    outputs: [ signal TimerOut { domain: OwnTimer type: Int default: 0 } ]
    domainFunctionCode: ''
}
constant Times[2] { value: [0.0, 0.002] type: Real }
constant Vals[2]  { value: [42, 84] type: Int }

sequencer TimerSeq {
    timerDomain: OwnTimer
    times: Times
    parameters: [Vals]
    backend: Sequencer::Timer
    onEvent: [
        TimerSeq.params[0] >> TimerOut;
    ]
}
)";
  ASSERT_TRUE(fix.compileSource("timer_own_domain", src, "OwnTimer"));
  fix.process(); // t=0.000 -> 42
  EXPECT_EQ(fix.get<int32_t>("TimerOut"), 42);
  fix.process(); // t=0.001
  fix.process(); // t=0.002 -> 84
  EXPECT_EQ(fix.get<int32_t>("TimerOut"), 84);
}

TEST(JitSequencerTest, TimerBackendWithClockAndNextDelay) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition TimerDom {
    framework: _DesktopFramework
    rate: 1000
    inputs: [
        signal HostClock { domain: TimerDom type: Real default: 0.0 }
    ]
    outputs: [
        signal OutVal { domain: TimerDom type: Int default: 0 }
        signal NextDelayOut { domain: TimerDom type: Real default: 0.0 }
        signal ClockErrOut { domain: TimerDom type: Real default: 0.0 }
    ]
    domainFunctionCode: ''
}

constant Times[3] { value: [0.0, 0.010, 0.020] type: Real }
constant Vals[3]  { value: [1, 2, 3] type: Int }

sequencer ClkSeq {
    domain: TimerDom
    times: Times
    parameters: [Vals]
    timeMode: Sequencer::Delta
    backend: Sequencer::Timer
    clock: HostClock
    telemetry: on
    onEvent: [
        ClkSeq.params[0] >> OutVal;
    ]
}

ClkSeq.nextDelay >> NextDelayOut;
ClkSeq.clockError >> ClockErrOut;
)";
  ASSERT_TRUE(fix.compileSource("timer_clock", src, "TimerDom"));

  // Irregular wakeup at t=1.000 -> latches t0=1.000, fires event 0, nextDelay=0.010
  fix.set<double>("HostClock", 1.000);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 1);
  EXPECT_NEAR(fix.get<double>("NextDelayOut"), 0.010, 1e-6);

  // Wakeup at t=1.006 -> not yet due, nextDelay=0.004
  fix.set<double>("HostClock", 1.006);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 1);
  EXPECT_NEAR(fix.get<double>("NextDelayOut"), 0.004, 1e-6);

  // Wakeup at t=1.012 -> 2ms late on event 1 (expected 0.010), nextDelay=0.018
  fix.set<double>("HostClock", 1.012);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 2);
  EXPECT_NEAR(fix.get<double>("ClockErrOut"), 0.002, 1e-6);
  EXPECT_NEAR(fix.get<double>("NextDelayOut"), 0.018, 1e-6);

  // Wakeup at t=1.030 -> fires event 2 (expected 0.030 -> 0ms error)
  fix.set<double>("HostClock", 1.030);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 3);
  EXPECT_NEAR(fix.get<double>("ClockErrOut"), 0.0, 1e-6);
}

TEST(JitSequencerTest, TriggerBackendExternalClock) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: -1
    inputs: [
        switch ExtStep { domain: SeqDom default: off }
    ]
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
        signal FireCount { domain: SeqDom type: Int default: 0 }
    ]
    domainFunctionCode: ''
}

constant StepCounts[3] { value: [0, 2, 1] type: Int }
constant Vals[3]       { value: [11, 22, 33] type: Int }

sequencer TrigSeq {
    domain: SeqDom
    times: StepCounts
    parameters: [Vals]
    backend: Sequencer::Trigger
    step: ExtStep
    onEvent: [
        TrigSeq.params[0] >> OutVal;
        FireCount + 1 >> FireCount;
    ]
}
)";
  ASSERT_TRUE(fix.compileSource("trigger_backend", src));

  // Process with ExtStep off -> nothing fires
  fix.set<bool>("ExtStep", false);
  fix.process();
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 0);

  // Pulse 1 -> fires event 0 (StepCounts[0]=0), elapsed becomes 1
  fix.set<bool>("ExtStep", true);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 1);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 11);

  // Pulse 2 -> elapsed=1 < 2, becomes 2
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 1);

  // Pulse 3 -> elapsed=2 >= 2 -> fires event 1 (22), remainder 0 -> becomes 1
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 2);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 22);

  // Pulse 4 -> elapsed=1 >= 1 -> fires event 2 (33)
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 3);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 33);
}

TEST(JitSequencerTest, LoopTimePhaseAlignedNonIntegerRate) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
        signal FireCount { domain: SeqDom type: Int default: 0 }
    ]
    domainFunctionCode: ''
}

constant Times[2] { value: [0.0, 0.01] type: Real }
constant Vals[2]  { value: [1, 2] type: Int }

sequencer PhaseSeq {
    domain: SeqDom
    times: Times
    parameters: [Vals]
    timeMode: Sequencer::Delta
    loopTime: 0.025
    onEvent: [
        PhaseSeq.params[0] >> OutVal;
        FireCount + 1 >> FireCount;
    ]
}
)";
  ASSERT_TRUE(fix.compileSource("looptime_phase", src));

  // Tick 0 (0.00): ev0
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 1);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 1);
  // Tick 1 (0.01): ev1
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 2);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 2);
  // Tick 2 (0.02): waiting for loopTime=0.025
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 2);
  // Tick 3 (0.03 >= 0.025): wraps with remainder 0.005, fires ev0!
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 3);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 1);
  // Tick 4 (0.015 >= 0.01): fires ev1!
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 4);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 2);
  // Tick 5 (0.025 >= 0.025): wraps with remainder 0.0, fires ev0!
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 5);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 1);
}

TEST(JitSequencerTest, BufferModeTableAndDynamicLength) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    inputs: [
        switch LoadNew { domain: SeqDom default: off }
        switch StartSig { domain: SeqDom default: off }
        switch StopSig { domain: SeqDom default: off }
        switch ResetSig { domain: SeqDom default: off }
    ]
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
        signal ActiveLen { domain: SeqDom type: Int default: 2 }
    ]
    domainFunctionCode: ''
}

buffer DynTimes {
    type: Real
    capacity: 4
    mode: Buffer::ModeTable
    domain: SeqDom
}

buffer DynVals {
    type: Int
    capacity: 4
    mode: Buffer::ModeTable
    domain: SeqDom
}

LoadNew >> reaction {
    domain: SeqDom
    streams: [
        0.0 >> DynTimes[0];
        0.01 >> DynTimes[1];
        0.01 >> DynTimes[2];
        100 >> DynVals[0];
        200 >> DynVals[1];
        300 >> DynVals[2];
        3 >> ActiveLen;
    ]
};

sequencer DynSeq {
    domain: SeqDom
    times: DynTimes
    parameters: [DynVals]
    length: ActiveLen
    autoStart: off
    start: StartSig
    stop: StopSig
    reset: ResetSig
    onEvent: [
        DynSeq.params[0] >> OutVal;
    ]
}
)";
  ASSERT_TRUE(fix.compileSource("buffer_modetable_length", src));

  // Load 3 events into mutable ModeTable buffers and start
  fix.set<bool>("LoadNew", true);
  fix.set<bool>("StartSig", true);
  fix.process();
  fix.set<bool>("LoadNew", false);
  fix.set<bool>("StartSig", false);
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 100);

  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 200);

  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 300);
}

TEST(JitSequencerTest, RateScaleTempoScaling) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    inputs: [
        signal Tempo { domain: SeqDom type: Real default: 2.0 }
    ]
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
    ]
    domainFunctionCode: ''
}

constant Times[2] { value: [0.0, 0.02] type: Real }
constant Vals[2]  { value: [5, 15] type: Int }

sequencer TempoSeq {
    domain: SeqDom
    times: Times
    parameters: [Vals]
    rateScale: Tempo
    onEvent: [
        TempoSeq.params[0] >> OutVal;
    ]
}
)";
  ASSERT_TRUE(fix.compileSource("rate_scale", src));

  // At 100 Hz with rateScale=2.0, each tick advances 0.02s
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 5);
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 15);
}

TEST(JitSequencerTest, RepeatCountWithLoopTime) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    outputs: [
        signal FireCount { domain: SeqDom type: Int default: 0 }
        switch Running { domain: SeqDom default: off }
    ]
    domainFunctionCode: ''
}

constant Times[1] { value: [0.0] type: Real }

sequencer RepSeq {
    domain: SeqDom
    times: Times
    loopTime: 0.02
    repeatCount: 2
    onEvent: [
        FireCount + 1 >> FireCount;
    ]
}

RepSeq.running >> Running;
)";
  ASSERT_TRUE(fix.compileSource("repeat_count_looptime", src));

  // Tick 0 (0.00): cycle 1 fires
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 1);
  EXPECT_TRUE(fix.get<bool>("Running"));
  // Tick 1 (0.01): waiting
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 1);
  // Tick 2 (0.02): wraps, cycle 2 fires
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 2);
  EXPECT_TRUE(fix.get<bool>("Running"));
  // Tick 3 (0.03): waiting
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 2);
  // Tick 4 (0.04): repeat reaches 2 -> stops!
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("FireCount"), 2);
  EXPECT_FALSE(fix.get<bool>("Running"));
}

TEST(JitSequencerTest, MaxEventsPerTickCapsBurstAndSignalsOverflow) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
        signal BurstOut { domain: SeqDom type: Int default: 0 }
        switch OverflowOut { domain: SeqDom default: off }
    ]
    domainFunctionCode: ''
}

constant Times[3] { value: [0.0, 0.0, 0.0] type: Real }
constant Vals[3]  { value: [10, 20, 30] type: Int }

sequencer BurstSeq {
    domain: SeqDom
    times: Times
    parameters: [Vals]
    maxEventsPerTick: 2
    onEvent: [
        BurstSeq.params[0] >> OutVal;
    ]
}

BurstSeq.burstCount >> BurstOut;
BurstSeq.burstOverflow >> OverflowOut;
)";
  ASSERT_TRUE(fix.compileSource("max_events_per_tick", src));

  // Tick 0: 3 events due, capped at 2 -> OutVal=20, burstCount=2, burstOverflow=on
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 20);
  EXPECT_EQ(fix.get<int32_t>("BurstOut"), 2);
  EXPECT_TRUE(fix.get<bool>("OverflowOut"));

  // Tick 1: remaining 1 event fires -> OutVal=30, burstCount=1, burstOverflow=off
  fix.process();
  EXPECT_EQ(fix.get<int32_t>("OutVal"), 30);
  EXPECT_EQ(fix.get<int32_t>("BurstOut"), 1);
  EXPECT_FALSE(fix.get<bool>("OverflowOut"));
}

TEST(JitSequencerTest, DeltaTicksWithFloatTimesEmitsWarningAndWorks) {
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: -1
    outputs: [
        signal OutVal { domain: SeqDom type: Int default: 0 }
    ]
    domainFunctionCode: ''
}

constant FloatTicks[2] { value: [0.0, 2.0] type: Real }
constant Vals[2]       { value: [7, 9] type: Int }

sequencer FloatTickSeq {
    domain: SeqDom
    times: FloatTicks
    parameters: [Vals]
    timeMode: Sequencer::Delta
    timeUnit: Sequencer::Ticks
    onEvent: [
        FloatTickSeq.params[0] >> OutVal;
    ]
}
)";
  // Succeeds with warning by default
  {
    SequencerFixture fix;
    ASSERT_TRUE(fix.compileSource("float_delta_ticks_ok", src));
    fix.process();
    EXPECT_EQ(fix.get<int32_t>("OutVal"), 7);
    fix.process();
    EXPECT_EQ(fix.get<int32_t>("OutVal"), 7);
    fix.process();
    EXPECT_EQ(fix.get<int32_t>("OutVal"), 9);
  }
  // Fails when warnings are treated as errors
  {
    SequencerFixture fix;
    fix.env.setDenyWarnings(true);
    EXPECT_FALSE(fix.compileSource("float_delta_ticks_deny", src));
  }
}

TEST(JitSequencerTest, RejectsMismatchedParameterTableSize) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    domainFunctionCode: ''
}

constant Times[3] { value: [0.0, 0.1, 0.2] type: Real }
constant BadParam[2] { value: [1, 2] type: Int }
signal Out { domain: SeqDom type: Int default: 0 }

sequencer BadSeq {
    domain: SeqDom
    times: Times
    parameters: [BadParam]
    onEvent: [
        BadSeq.params[0] >> Out;
    ]
}
)";
  EXPECT_FALSE(fix.compileSource("bad_param_size", src));
}

TEST(JitSequencerTest, RejectsOutOfBoundsParamIndex) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: 100
    domainFunctionCode: ''
}

constant Times[2] { value: [0.0, 0.1] type: Real }
constant Notes[2] { value: [60, 64] type: Int }
signal Out { domain: SeqDom type: Int default: 0 }

sequencer OobSeq {
    domain: SeqDom
    times: Times
    parameters: [Notes]
    onEvent: [
        OobSeq.params[1] >> Out;
    ]
}
)";
  EXPECT_FALSE(fix.compileSource("oob_param_index", src));
}

TEST(JitSequencerTest, RejectsSecondsInUnratedDomainWithoutClock) {
  SequencerFixture fix;
  const std::string src = R"(
_domainDefinition SeqDom {
    framework: _DesktopFramework
    rate: -1
    domainFunctionCode: ''
}

constant Times[2] { value: [0.0, 0.1] type: Real }
signal Out { domain: SeqDom type: Int default: 0 }

sequencer BadRateSeq {
    domain: SeqDom
    times: Times
    timeUnit: Sequencer::Seconds
    onEvent: [
        1 >> Out;
    ]
}
)";
  EXPECT_FALSE(fix.compileSource("bad_unrated_seconds", src));
}

} // namespace
