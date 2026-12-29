#include "stride/testing/perfanalyzer.hpp"
#include <numeric>
#include <algorithm>
#include <cmath>
#include <chrono>

#include "gtest/gtest.h"

namespace strd::test {

void PerfMetrics::recordToGTest(const std::string& prefix) const {
    std::string p = prefix.empty() ? "" : (prefix + "_");
    ::testing::Test::RecordProperty(p + "Min_ns", std::to_string(minNs));
    ::testing::Test::RecordProperty(p + "Mean_ns", std::to_string(meanNs));
    ::testing::Test::RecordProperty(p + "Median_ns", std::to_string(medianNs));
    ::testing::Test::RecordProperty(p + "P99_ns", std::to_string(p99Ns));
    ::testing::Test::RecordProperty(p + "Max_ns", std::to_string(maxNs));
    ::testing::Test::RecordProperty(p + "StdDev_ns", std::to_string(stddevNs));
    ::testing::Test::RecordProperty(p + "CV_Jitter", std::to_string(cv));
    ::testing::Test::RecordProperty(p + "Iterations", std::to_string(iterations));
    ::testing::Test::RecordProperty(p + "CallsPerSample", std::to_string(callsPerSample));
    ::testing::Test::RecordProperty(p + "Overhead_ns", std::to_string(overheadNs));
}

namespace {

using Clock = std::chrono::steady_clock;

// Nanoseconds taken by `calls` calls of func, timed as one span.
double timeBatchNs(const std::function<void()>& func, size_t calls) {
    auto start = Clock::now();
    for (size_t c = 0; c < calls; ++c) {
        func();
    }
    auto end = Clock::now();
    return std::chrono::duration<double, std::nano>(end - start).count();
}

// The smallest batch of calls that lasts at least targetNs.
size_t calibrateCallsPerSample(const std::function<void()>& func, double targetNs) {
    constexpr size_t kMaxCalls = size_t(1) << 24;
    size_t calls = 1;
    while (calls < kMaxCalls && timeBatchNs(func, calls) < targetNs) {
        calls *= 2;
    }
    return calls;
}

// Per-call cost of the timing loop itself: the clock reads spread over the
// batch, the loop, and a call through std::function into an empty lambda.
// The minimum of several runs, since overhead is the floor, not the average.
double measureOverheadNs(size_t callsPerSample) {
    const std::function<void()> empty = []() {};
    constexpr int kRuns = 32;
    double best = timeBatchNs(empty, callsPerSample);
    for (int r = 1; r < kRuns; ++r) {
        best = std::min(best, timeBatchNs(empty, callsPerSample));
    }
    return best / static_cast<double>(callsPerSample);
}

} // namespace

PerfMetrics PerfAnalyzer::profileFunction(size_t warmupRuns, size_t measureRuns, const std::function<void()>& func) {
    if (measureRuns == 0) return {};

    // 1. Warm-up
    for (size_t i = 0; i < warmupRuns; ++i) {
        func();
    }

    // 2. Time batches of calls: one call between two clock reads would mostly
    //    measure the clock, which costs as much as a small process tick.
    const size_t callsPerSample = calibrateCallsPerSample(func, kTargetSampleNs);
    const double overheadNs = measureOverheadNs(callsPerSample);

    std::vector<double> samples;
    samples.reserve(measureRuns);

    for (size_t i = 0; i < measureRuns; ++i) {
        double perCallNs = timeBatchNs(func, callsPerSample) / static_cast<double>(callsPerSample);
        samples.push_back(std::max(0.0, perCallNs - overheadNs));
    }

    std::sort(samples.begin(), samples.end());

    double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
    double mean = sum / samples.size();

    double sq_sum = 0.0;
    for (double val : samples) {
        double diff = val - mean;
        sq_sum += diff * diff;
    }
    double stddev = std::sqrt(sq_sum / samples.size());
    double cv = (mean > 0.0) ? (stddev / mean) : 0.0;

    PerfMetrics metrics;
    metrics.minNs = samples.front();
    metrics.maxNs = samples.back();
    metrics.meanNs = mean;
    metrics.medianNs = samples[samples.size() / 2];
    metrics.p99Ns = samples[static_cast<size_t>(samples.size() * 0.99)];
    metrics.stddevNs = stddev;
    metrics.cv = cv;
    metrics.iterations = measureRuns;
    metrics.callsPerSample = callsPerSample;
    metrics.overheadNs = overheadNs;

    return metrics;
}

} // namespace strd::test
