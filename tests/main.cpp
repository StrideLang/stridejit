#include "gtest/gtest.h"
#include "stride/utils/logger.h"

#include <cstdlib>
#include <string>

class BufferedLogTestListener : public ::testing::EmptyTestEventListener {
public:
  void OnTestStart(const ::testing::TestInfo &) override {
    strd::Logger::startBuffering();
  }

  void OnTestEnd(const ::testing::TestInfo &testInfo) override {
    if (testInfo.result()->Failed()) {
      std::cerr << "\n[STRIDE LOGS FOR FAILED TEST: "
                << testInfo.test_suite_name() << "." << testInfo.name()
                << "]\n";
      strd::Logger::flushBuffer(&std::cerr);
      std::cerr << "[END STRIDE LOGS]\n";
    } else {
      strd::Logger::clearBuffer();
    }
    strd::Logger::stopBuffering();
  }
};

#include "testcacheguard.hpp"

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  // STRIDE_VERBOSE=1 adds the DEBUG trace (what is being compiled) to the
  // log a failed test prints
  if (const char *verbose = std::getenv("STRIDE_VERBOSE")) {
    if (std::string(verbose) == "1" || std::string(verbose) == "on") {
      strd::Logger::enableDebug();
    }
  }
  ::testing::TestEventListeners &listeners =
      ::testing::UnitTest::GetInstance()->listeners();
  listeners.Append(new BufferedLogTestListener());
  listeners.Append(new strd::test::DisableCacheTestListener());
  return RUN_ALL_TESTS();
}

