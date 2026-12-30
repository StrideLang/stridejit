#include <algorithm>
#include <filesystem>
#include <optional>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "stride/stridejit/strideenvironment.hpp"
#include "stride/utils/astquery.h"
#include "stride/testing/floatmode.hpp"
#include "stride/testing/functiontestrunner.hpp"
#include "stride/testing/specextractor.hpp"
#include "stride/testing/testreporter.hpp"
#include "stride/testing/testspec.hpp"
#include "stride/utils/cachemanager.h"
#include "stride/utils/logger.h"

namespace fs = std::filesystem;
using namespace strd;
using namespace strd::test;

// The platform flag stridetest implements (floatmode.hpp), as the desktop
// drivers do for the threads they run
const char *const kFlushDenormalsFlag = "_FlushDenormals";

// Whether the thread that runs the domain flushes subnormal numbers to zero.
// The setting belongs to the resource that owns the thread, so it is looked up
// in the domain, then in the domains it runs inside: the first that has
// _FlushDenormals gives its value (a domainSettings' value, or the default).
// A domain no thread resource runs, such as one only a host steps, has it off.
bool domainFlushesDenormals(const ResourcePlan &plan,
                            const std::string &domain) {
  std::string name = domain;
  for (size_t depth = 0; !name.empty() && depth <= plan.domains.size();
       depth++) {
    if (auto it = plan.runtimeSettings.find(name);
        it != plan.runtimeSettings.end()) {
      for (const auto &setting : it->second) {
        if (setting.name == kFlushDenormalsFlag) {
          return setting.value == 1.0;
        }
      }
    }
    auto decl = plan.domains.find(name);
    if (decl == plan.domains.end() || !decl->second) {
      return false;
    }
    auto parent = decl->second->getPropertyValue("parentDomain");
    if (!parent || parent->getNodeType() == AST::None) {
      return false;
    }
    name = ASTQuery::getNodeName(parent);
  }
  return false;
}

void printUsage(const char *progName) {
  std::cout << "Stride Unit Test Runner (stridetest)\n\n"
            << "Usage: " << progName << " <test_file_or_dir> [options]\n\n"
            << "Options:\n"
            << "  --repeat, -r, -n <N> Run each test N times\n"
            << "  --lib <path>         Path to compiled shared library (.so / "
               ".dll) for AOT execution\n"
            << "  --junit <path>       Generate JUnit XML report at specified "
               "file path\n"
            << "  --root <path>        Explicit STRIDEROOT path for library "
               "definitions\n"
            << "  -O0, -O1, -O2, -O3   Optimization level of the JIT (default 2);\n"
            << "                       comparing -O0 with -O2 finds code that\n"
            << "                       depends on the optimizer\n"
            << "  --no-cache           Disable AST and binary cache completely\n"
            << "  --force, -f          Force recompilation bypassing cached AST and binaries\n"
            << "  -v, --verbose        Enable verbose output\n"
            << "  -h, --help           Display this help message\n";
}

int main(int argc, char *argv[]) {
  // Never read from cache during tests, but always regenerate cache files.
  CacheManager::instance().setEnabled(true);
  CacheManager::instance().setForceRecompile(true);
#ifdef _WIN32
  _putenv("STRIDE_FORCE_RECOMPILE=1");
#else
  setenv("STRIDE_FORCE_RECOMPILE", "1", 1);
#endif

  if (argc < 2) {
    printUsage(argv[0]);
    return 1;
  }

  std::string targetPath;
  std::string libPath;
  std::string junitPath;
  std::string strideRoot;
  int repeatCount = 1;
  int optimizationLevel = -1; // the environment's default
  bool verbose = false;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "-h" || arg == "--help") {
      printUsage(argv[0]);
      return 0;
    } else if (arg == "-v" || arg == "--verbose") {
      verbose = true;
      Logger::enableDebug();
    } else if (arg == "--no-cache") {
      CacheManager::instance().setEnabled(false);
#ifdef _WIN32
      _putenv("STRIDE_NO_CACHE=1");
#else
      setenv("STRIDE_NO_CACHE", "1", 1);
#endif
    } else if (arg == "--force" || arg == "-f" || arg == "--force-recompile") {
      CacheManager::instance().setForceRecompile(true);
#ifdef _WIN32
      _putenv("STRIDE_FORCE_RECOMPILE=1");
#else
      setenv("STRIDE_FORCE_RECOMPILE", "1", 1);
#endif
    } else if ((arg == "--repeat" || arg == "-r" || arg == "-n") &&
               i + 1 < argc) {
      try {
        repeatCount = std::stoi(argv[++i]);
        if (repeatCount < 1) {
          std::cerr << "Error: Repeat count must be a positive integer.\n";
          return 1;
        }
      } catch (...) {
        std::cerr << "Error: Invalid repeat count: " << argv[i] << "\n";
        return 1;
      }
    } else if (arg == "--lib" && i + 1 < argc) {
      libPath = argv[++i];
    } else if (arg == "--junit" && i + 1 < argc) {
      junitPath = argv[++i];
    } else if (arg == "--root" && i + 1 < argc) {
      strideRoot = argv[++i];
    } else if (arg.size() == 3 && arg[0] == '-' && arg[1] == 'O' &&
               arg[2] >= '0' && arg[2] <= '3') {
      optimizationLevel = arg[2] - '0';
    } else if (arg[0] != '-') {
      targetPath = arg;
    } else {
      std::cerr << "Unknown option: " << arg << "\n";
      printUsage(argv[0]);
      return 1;
    }
  }

  if (targetPath.empty()) {
    std::cerr << "Error: No test file or directory specified.\n";
    return 1;
  }

  if (!fs::exists(targetPath)) {
    std::cerr << "Error: Path does not exist: " << targetPath << "\n";
    return 1;
  }

  std::vector<std::string> testFiles;
  if (fs::is_directory(targetPath)) {
    for (const auto &entry : fs::recursive_directory_iterator(targetPath)) {
      if (entry.is_regular_file() && entry.path().extension() == ".stride") {
        testFiles.push_back(entry.path().string());
      }
    }
  } else {
    testFiles.push_back(targetPath);
  }

  if (testFiles.empty()) {
    std::cout << "No .stride test files found.\n";
    return 0;
  }

  TestReporter reporter;

  for (int rep = 0; rep < repeatCount; ++rep) {
    for (const auto &file : testFiles) {
      auto specs = SpecExtractor::extractTestsFromFile(file);
      if (specs.empty()) {
        if (verbose && rep == 0) {
          std::cout << "Skipping " << file
                    << " (no functionTest declarations found)\n";
        }
        continue;
      }

      if (!libPath.empty()) {
        // AOT shared library execution mode
        FunctionTestRunner runner(libPath);
        if (!runner.isLoaded()) {
          std::cerr << "Error loading shared library: "
                    << runner.getErrorMessage() << "\n";
          return 1;
        }
        for (const auto &spec : specs) {
          FunctionTestSpec runSpec = spec;
          if (repeatCount > 1) {
            runSpec.testName =
                spec.testName + " [run " + std::to_string(rep + 1) + "]";
          }
          auto res = runner.runTest(spec);
          reporter.addResult(runSpec, res);
        }
      } else {
        // JIT in-memory execution mode
        StrideEnvironment strenv(strideRoot);
        if (optimizationLevel >= 0) {
          strenv.setOptimizationLevel(optimizationLevel);
        }
        if (!strenv.generateIr(file, /*emitAllFunctions=*/true)) {
          std::cerr << "Error compiling IR for: " << file << "\n";
          for (const auto &spec : specs) {
            FunctionTestSpec runSpec = spec;
            if (repeatCount > 1) {
              runSpec.testName =
                  spec.testName + " [run " + std::to_string(rep + 1) + "]";
            }
            TestRunResult res;
            res.passed = false;
            res.errorMessage = "Failed to generate IR from Stride source";
            reporter.addResult(runSpec, res);
          }
          continue;
        }

        // Each test runs in its domain's floating-point mode, as the
        // domain's driver would run it
        const ResourcePlan plan = strenv.resourcePlan();

        strenv.initializeJIT();
        if (!strenv.compileInMemory()) {
          std::cerr << "Error compiling JIT in memory for: " << file << "\n";
          for (const auto &spec : specs) {
            FunctionTestSpec runSpec = spec;
            if (repeatCount > 1) {
              runSpec.testName =
                  spec.testName + " [run " + std::to_string(rep + 1) + "]";
            }
            TestRunResult res;
            res.passed = false;
            res.errorMessage = "Failed to compile JIT in memory";
            reporter.addResult(runSpec, res);
          }
          continue;
        }

        for (const auto &spec : specs) {
          std::string procName = spec.functionName + "_process";
          auto entrySym = strenv.getFunction(procName);
          std::string targetFuncName = procName;
          if (!entrySym) {
            llvm::consumeError(entrySym.takeError());
            entrySym = strenv.getFunction(spec.functionName);
            targetFuncName = spec.functionName;
          }

          FunctionTestSpec runSpec = spec;
          if (repeatCount > 1) {
            runSpec.testName =
                spec.testName + " [run " + std::to_string(rep + 1) + "]";
          }

          if (!entrySym) {
            llvm::consumeError(entrySym.takeError());
            TestRunResult res;
            res.passed = false;
            res.errorMessage = "Could not find entry function: " + procName +
                               " or " + spec.functionName;
            reporter.addResult(runSpec, res);
            continue;
          }

          void *fnPtr = reinterpret_cast<void *>(entrySym->getValue());
          FunctionTestRunner runner(fnPtr);

          auto invokerSym = strenv.getFunction(targetFuncName + "_invoker");
          if (!invokerSym) {
            llvm::consumeError(invokerSym.takeError());
            invokerSym = strenv.getFunction(spec.functionName + "_invoker");
          }
          if (invokerSym) {
            runner.setInvokerFunction(
                reinterpret_cast<void *>(invokerSym->getValue()));
          } else {
            llvm::consumeError(invokerSym.takeError());
          }

          auto argInfos = strenv.getFunctionArgs(targetFuncName);
          if (argInfos.empty()) {
            argInfos = strenv.getFunctionArgs(spec.functionName);
          }
          runner.setFunctionArgs(argInfos);

          std::shared_ptr<void> state =
              strenv.allocateSharedState(spec.functionName);
          if (!state && targetFuncName != spec.functionName) {
            state = strenv.allocateSharedState(targetFuncName);
          }
          if (state) {
            runner.setStatePointer(state.get());
            runner.setStateAccessor(
                {[&strenv, &spec](void *statePtr, const std::string &name,
                                  double val) {
                   strenv.setStateVar<double>(statePtr, name, val, std::nullopt,
                                              spec.functionName);
                 },
                 [&strenv, &spec](const void *statePtr,
                                  const std::string &name) {
                   return strenv
                       .getStateVar<double>(statePtr, name, std::nullopt,
                                            spec.functionName)
                       .value_or(0.0);
                 },
                 [&strenv, &spec](const void *statePtr,
                                  const std::string &name) {
                   return strenv
                       .getStateVar<double>(statePtr, name, std::nullopt,
                                            spec.functionName)
                       .has_value();
                 },
                 [&strenv, &spec](void *statePtr, const std::string &name,
                                  size_t index, double val) {
                   strenv.setStateVar<double>(statePtr, name, val,
                                              static_cast<int>(index),
                                              spec.functionName);
                 },
                 [&strenv, &spec](const void *statePtr,
                                  const std::string &name, size_t index) {
                   return strenv
                       .getStateVar<double>(statePtr, name,
                                            static_cast<int>(index),
                                            spec.functionName)
                       .value_or(0.0);
                 },
                 [&strenv, &spec](const void *statePtr,
                                  const std::string &name) {
                   return strenv
                       .getStateVar<double>(statePtr, name, 0,
                                            spec.functionName)
                       .has_value();
                 }});
          }

          // The settings a domainSettings gives the test, which stridetest
          // applies as the target's driver would. Of the rest, those of the
          // thread that runs the target apply
          std::optional<bool> testFlush;
          std::string unapplied;
          if (auto settings = plan.testSettings.find(spec.testName);
              settings != plan.testSettings.end()) {
            for (const auto &[name, value] : settings->second.values) {
              if (name == kFlushDenormalsFlag) {
                testFlush = value == 1.0;
              } else {
                unapplied += (unapplied.empty() ? "" : ", ") + name;
              }
            }
          }
          if (!unapplied.empty()) {
            TestRunResult res;
            res.passed = false;
            res.errorMessage = "stridetest cannot apply " + unapplied +
                               " to a test. It applies: " + kFlushDenormalsFlag;
            reporter.addResult(runSpec, res);
            continue;
          }
          const bool flush =
              testFlush ? *testFlush
                        : domainFlushesDenormals(plan, spec.functionName);
          if (flush && !canFlushDenormals()) {
            TestRunResult res;
            res.passed = false;
            const std::string who =
                testFlush ? std::string("The test's domainSettings")
                          : "'" + spec.functionName + "'";
            res.errorMessage =
                who + " has " + kFlushDenormalsFlag + " on, which this processor cannot do";
            reporter.addResult(runSpec, res);
            continue;
          }
          const FloatMode ownMode = flushDenormals(flush);

          // Initialize domain state (runs onInit and <domain>_reset, which
          // populates reset-domain values such as multidomain module ports).
          std::string initName = spec.functionName + "_init";
          auto initInvokerSym = strenv.getFunction(initName + "_invoker");
          if (initInvokerSym) {
            auto initArgs = strenv.getFunctionArgs(initName);
            std::vector<std::vector<uint8_t>> initScratch;
            std::vector<void *> initPtrs(initArgs.size(), nullptr);
            for (size_t i = 0; i < initArgs.size(); ++i) {
              if (initArgs[i].role == FunctionArgInfo::Role::State) {
                initPtrs[i] = state.get();
              } else {
                size_t elemSize = initArgs[i].type == DataType::INT32
                                      ? sizeof(int32_t)
                                      : (initArgs[i].type == DataType::BOOL
                                             ? sizeof(uint8_t)
                                             : sizeof(double));
                size_t count = initArgs[i].count > 0 ? initArgs[i].count : 1;
                initScratch.emplace_back(elemSize * count, 0);
                initPtrs[i] = initScratch.back().data();
              }
            }
            auto initFn =
                reinterpret_cast<int32_t (*)(void **)>(initInvokerSym->getValue());
            initFn(initPtrs.data());
          } else {
            llvm::consumeError(initInvokerSym.takeError());
          }

          auto res = runner.runTest(spec);
          restoreFloatMode(ownMode);
          res.flushDenormals = flush;
          reporter.addResult(runSpec, res);
        }
      }
    }
  }

  reporter.printConsoleSummary(std::cout);

  // Running nothing is not a pass: a file without functionTest declarations
  // (or one whose tests were not found) would otherwise succeed silently.
  if (reporter.passedTests() + reporter.failedTests() == 0) {
    std::cerr << "Error: no functionTest declarations found in " << targetPath
              << "\n";
    return 1;
  }

  if (!junitPath.empty()) {
    std::ofstream xmlFile(junitPath);
    if (xmlFile.is_open()) {
      xmlFile << reporter.generateJUnitXml("StrideUnitTests");
      if (verbose) {
        std::cout << "JUnit XML report generated at: " << junitPath << "\n";
      }
    } else {
      std::cerr << "Warning: Could not open JUnit output file: " << junitPath
                << "\n";
    }
  }

  return reporter.failedTests() > 0 ? 1 : 0;
}
