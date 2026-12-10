#include "gtest/gtest.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>

#include "stride/parser/ast.h"
#include "stride/parser/declarationnode.h"
#include "stride/parser/valuenode.h"
#include "stride/stridejit/numberexprast.hpp"
#include "stride/stridejit/stridecompiler.hpp"
#include "stride/stridejit/strideenvironment.hpp"
#include "stride/stridegen/codevalidator.hpp"
#include "stride/utils/astfunctions.h"
#include "stride/utils/cachemanager.h"
#include "testcacheguard.hpp"

#include "llvm/Support/TargetSelect.h"

namespace {

using namespace strd;

// ============================================================================
// StrideEnvironment Initialization Tests
// ============================================================================

TEST(StrideEnvironmentTest, DefaultConstruction) {
  strd::StrideEnvironment env;

  EXPECT_NE(env.mStrideEnv.TheContext, nullptr);
  EXPECT_NE(env.mStrideEnv.TheModule, nullptr);
}

TEST(StrideEnvironmentTest, ConstructionWithStrideRoot) {
  strd::StrideEnvironment env("./test_root");

  EXPECT_NE(env.mStrideEnv.TheContext, nullptr);
}

TEST(StrideEnvironmentTest, IncludePathsManagement) {
  strd::StrideEnvironment env;
  EXPECT_TRUE(env.getIncludePaths().empty());

  env.addIncludePath("/path/one");
  env.addIncludePath("/path/two");
  EXPECT_EQ(env.getIncludePaths().size(), 2);
  EXPECT_EQ(env.getIncludePaths()[0], "/path/one");
  EXPECT_EQ(env.getIncludePaths()[1], "/path/two");

  env.setIncludePaths({"/custom/path"});
  EXPECT_EQ(env.getIncludePaths().size(), 1);
  EXPECT_EQ(env.getIncludePaths()[0], "/custom/path");
}

// ============================================================================
// IR Generation Tests
// ============================================================================

TEST(StrideEnvironmentTest, GenerateIRFromInvalidPath) {
  strd::StrideEnvironment env;

  bool ret = env.generateIr("nonexistent_file_xyz.stride");
  EXPECT_FALSE(ret);
}

TEST(StrideEnvironmentTest, ProcessTreeWithValidAST) {
  strd::StrideEnvironment env;

  // Create a minimal valid AST
  strd::ASTNode tree =
      strd::AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR "passthru.stride");

  if (tree != nullptr) {
    EXPECT_NO_THROW(env.prepareTree(tree));
  }
}

// ============================================================================
// JIT Compilation Tests
// ============================================================================

TEST(StrideEnvironmentTest, InitializeJIT) {
  strd::StrideEnvironment env;

  // Initialize JIT - should not crash
  env.initializeJIT();
}

TEST(StrideEnvironmentTest, JITIsNull) {
  strd::StrideEnvironment env;

  // JIT is initially null
  EXPECT_EQ(env.JIT, nullptr);
}

// ============================================================================
// Compiler State Access Tests
// ============================================================================

TEST(StrideEnvironmentTest, AccessCompilerState) {
  strd::StrideEnvironment env;

  EXPECT_NE(env.mStrideEnv.TheContext, nullptr);
  EXPECT_NE(env.mStrideEnv.TheModule, nullptr);
  EXPECT_NE(env.mStrideEnv.Builder, nullptr);
}

// ============================================================================
// Multi-Instance Tests
// ============================================================================

TEST(StrideEnvironmentTest, MultipleInstances) {
  strd::StrideEnvironment env1;
  strd::StrideEnvironment env2;

  EXPECT_NE(env1.mStrideEnv.TheContext.get(), env2.mStrideEnv.TheContext.get());
  EXPECT_NE(env1.mStrideEnv.TheModule.get(), env2.mStrideEnv.TheModule.get());
}

// ============================================================================
// Error Handling Tests
// ============================================================================

TEST(StrideEnvironmentTest, GetFunctionBeforeCompilation) {
  strd::StrideEnvironment env;

  auto result = env.getFunction("SomeFunction");

  // Should return error since JIT is not initialized
  EXPECT_FALSE((bool)result);
  llvm::consumeError(result.takeError());
}

TEST(StrideEnvironmentTest, EmitCHeaderAndObjectFile) {
  strd::StrideEnvironment env;
  bool ok = env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "passthru.stride");
  ASSERT_TRUE(ok);

  std::string headerStr = env.generateCHeaderString();
  EXPECT_FALSE(headerStr.empty());
  EXPECT_NE(headerStr.find("#ifndef"), std::string::npos);
  EXPECT_NE(headerStr.find("extern \"C\""), std::string::npos);
  EXPECT_NE(headerStr.find("RootDomain_process"), std::string::npos);

  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stride_test_aot";
  std::filesystem::create_directories(tempDir);

  std::string headerPath = (tempDir / "passthru.h").string();
  EXPECT_TRUE(env.emitCHeader(headerPath));
  EXPECT_TRUE(std::filesystem::exists(headerPath));

  std::string objPathHost = (tempDir / "passthru_host.o").string();
  EXPECT_TRUE(env.emitObjectFile(objPathHost));
  EXPECT_TRUE(std::filesystem::exists(objPathHost));
  EXPECT_GT(std::filesystem::file_size(objPathHost), 0);

  // Cross-compile to Cortex-M0+ (RP2040)
  std::string objPathArm = (tempDir / "passthru_arm.o").string();
  EXPECT_TRUE(
      env.emitObjectFile(objPathArm, "thumbv6m-none-eabi", "cortex-m0plus"));
  EXPECT_TRUE(std::filesystem::exists(objPathArm));
  EXPECT_GT(std::filesystem::file_size(objPathArm), 0);

  std::filesystem::remove_all(tempDir);
}

// Every library file validates as a program of its own, so each of its
// declarations is checked, not only those some test uses. On its own a file
// lacks two kinds of names, the only errors allowed:
//   - modules of its package, which a program gets with the package's import
//   - platform modules that only some frameworks provide (I2C), or none yet
//     (those files say so)
TEST(StrideEnvironmentTest, EveryLibraryFileValidates) {
  const std::set<std::string> namesFromContext = {
      // Dsp
      "BiQuad", "Section", "Oscillator",
      // The I2C frameworks (AVR, STM32, Pico)
      "__I2cWriteByte", "__I2cReadByte", "__I2cWriteReg8", "__I2cReadReg8",
      "__I2cReadReg16",
      // Not available yet
      "__DebugPrint", "__ExitDomain", "__ConsolePrint", "__ConsolePrintln",
      "__ConsoleLog", "__MidiNoteOut", "__MidiNoteIn", "__MidiCcOut",
      "__MidiCcIn", "__OscIn", "__OscOut", "__SerialOut", "__SerialIn",
      "_SerialPrintModule"};
  // The errors a log reports that aren't one of those names
  auto unexplainedErrors = [&](const std::string &logs) {
    std::vector<std::string> unexplained;
    std::istringstream lines(logs);
    std::string line;
    const std::string undeclared = "Undeclared Symbol '";
    while (std::getline(lines, line)) {
      const bool isDiagnostic = line.find("Line ") != std::string::npos &&
                                line.find(" : ") != std::string::npos;
      if (!isDiagnostic || line.find("Warning") != std::string::npos) {
        continue;
      }
      auto at = line.find(undeclared);
      if (at != std::string::npos) {
        at += undeclared.size();
        const std::string name = line.substr(at, line.find('\'', at) - at);
        if (namesFromContext.count(name)) {
          continue;
        }
      }
      unexplained.push_back(line);
    }
    return unexplained;
  };
  const std::filesystem::path libraryDir =
      std::filesystem::path(strd::ASTFunctions::getDefaultStrideRoot()) /
      "library" / "1.0";
  ASSERT_TRUE(std::filesystem::is_directory(libraryDir)) << libraryDir;
  std::vector<std::filesystem::path> files;
  for (const auto &entry :
       std::filesystem::recursive_directory_iterator(libraryDir)) {
    const auto relative =
        std::filesystem::relative(entry.path(), libraryDir).generic_string();
    if (entry.is_regular_file() && entry.path().extension() == ".stride" &&
        relative.rfind("tests/", 0) != 0 && relative.rfind("doc/", 0) != 0) {
      files.push_back(entry.path());
    }
  }
  ASSERT_GT(files.size(), 50u);
  for (const auto &file : files) {
    strd::Logger::startBuffering();
    auto tree = strd::AST::parseFile(file.generic_string().c_str());
    bool ok = tree != nullptr;
    if (ok) {
      strd::StrideEnvironment env;
      ok = env.prepareTree(tree);
    }
    const std::string logs = strd::Logger::getBufferedOutput();
    if (ok) {
      continue;
    }
    ASSERT_NE(tree, nullptr) << file.generic_string() << "\n" << logs;
    const auto unexplained = unexplainedErrors(logs);
    EXPECT_TRUE(unexplained.empty() &&
                logs.find("Undeclared Symbol") != std::string::npos)
        << file.generic_string() << "\n"
        << (unexplained.empty() ? logs : unexplained.front());
  }
}

// ============================================================================
// AST Caching Performance Benchmark Tests
// ============================================================================

TEST(StrideEnvironmentTest, BenchmarkASTCacheVsParse) {
  strd::test::ScopedCacheEnable cacheGuard;

  std::filesystem::path fixturePath =
      STRIDEJIT_TESTS_SOURCE_DIR "module.stride";
  ASSERT_TRUE(std::filesystem::exists(fixturePath));

  std::filesystem::path tempDir = cacheGuard.tempDir() / "stride_bench_ast";
  std::filesystem::create_directories(tempDir);
  std::filesystem::path largeFixture = tempDir / "large_benchmark.stride";

  {
    std::ofstream out(largeFixture);
    out << "_domainDefinition BenchmarkDomain {\n"
        << "  framework: _DesktopFramework\n"
        << "  rate: -1\n"
        << "  outputs: [\n"
        << "    signal Out { domain: BenchmarkDomain type: Real }\n"
        << "  ]\n"
        << "  domainFunctionCode: ''\n"
        << "}\n\n";

    for (int m = 0; m < 20; ++m) {
      out << "module Mod" << m << " {\n"
          << "  ports: [\n"
          << "    mainInputPort InP { entity: InB }\n"
          << "    mainOutputPort OutP { entity: OutB }\n"
          << "  ]\n"
          << "  entities: [\n"
          << "    signal InB { domain: OutP.domain type: OutP.type }\n"
          << "    signal OutB { domain: OutP.domain type: OutP.type }\n"
          << "  ]\n"
          << "  streams: [\n"
          << "    InB + " << (m + 1.0) << " >> OutB;\n"
          << "  ]\n"
          << "}\n\n";
    }

    out << "3.0 >> Mod0()";
    for (int m = 1; m < 20; ++m) {
      out << " >> Mod" << m << "()";
    }
    out << " >> Out;\n";
  }

  auto runBenchmarkForFile = [](const std::filesystem::path &filePath,
                                const std::string &label, int iterations) {
    // 1. Warm-up and populate the cache
    strd::CacheManager::instance().setEnabled(true);
    strd::CacheManager::instance().clearCache();

    // The tag the environment stores the prepared tree under
    std::string cacheTag;
    {
      strd::StrideEnvironment env;
      ASSERT_TRUE(env.generateIr(filePath.generic_string()));
      cacheTag = env.getPreparedAstCacheTag();
    }

    // 2. Measure Cold Runs (pure AST parse + prepareTree + preprocess)
    auto tStartCold = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < iterations; ++i) {
      auto tree = strd::AST::parseFile(filePath.generic_string().c_str());
      ASSERT_NE(tree, nullptr);
      strd::StrideEnvironment env;
      env.prepareTree(tree);
      strd::ScopeStack globalScope;
      globalScope.push_back({tree, {}});
      strd::ASTFunctions::preprocess(tree, &globalScope);
    }
    auto tEndCold = std::chrono::high_resolution_clock::now();
    double coldAvgUs =
        std::chrono::duration<double, std::micro>(tEndCold - tStartCold)
            .count() /
        iterations;

    // 3. Measure Warm Runs (CacheManager loadCachedAST from .scache)
    auto tStartWarm = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < iterations; ++i) {
      auto cached = strd::CacheManager::instance().loadCachedAST(
          filePath, {}, cacheTag);
      ASSERT_NE(cached, nullptr);
    }
    auto tEndWarm = std::chrono::high_resolution_clock::now();
    double warmAvgUs =
        std::chrono::duration<double, std::micro>(tEndWarm - tStartWarm)
            .count() /
        iterations;

    double speedup = coldAvgUs / (warmAvgUs > 0.0 ? warmAvgUs : 0.001);

    std::cout << "\n======================================================\n";
    std::cout << " [AST CACHE BENCHMARK] " << label << " (" << iterations
              << " iterations)\n";
    std::cout << " File: " << filePath.filename().string() << "\n";
    std::cout << " Cold AST Time (Parse + Prepare + Preprocess): "
              << (coldAvgUs >= 1000.0 ? coldAvgUs / 1000.0 : coldAvgUs)
              << (coldAvgUs >= 1000.0 ? " ms" : " us") << " (avg)\n";
    std::cout << " Warm AST Time (Cached .scache Deserialization):"
              << (warmAvgUs >= 1000.0 ? warmAvgUs / 1000.0 : warmAvgUs)
              << (warmAvgUs >= 1000.0 ? " ms" : " us") << " (avg)\n";
    std::cout << " AST Phase Speedup: " << speedup << "x faster\n";
    std::cout << " Time saved per file: " << (coldAvgUs - warmAvgUs) / 1000.0
              << " ms\n";
    std::cout << "======================================================\n"
              << std::endl;
  };

  runBenchmarkForFile(fixturePath, "Standard Fixture (module.stride)", 10);
  runBenchmarkForFile(largeFixture, "Large Pipeline (20 Modules, 40 Signals)",
                      5);
}

TEST(StrideEnvironmentTest, CompiledObjectAndBitcodeCaching) {
  strd::test::ScopedCacheEnable cacheGuard;

  std::filesystem::path tempDir =
      cacheGuard.tempDir() / "stride_obj_cache_test";
  std::filesystem::create_directories(tempDir);
  std::filesystem::path sourceFile = tempDir / "AddTest.stride";

  {
    std::ofstream out(sourceFile);
    out << "_domainDefinition TestDomain {\n"
        << "  framework: _DesktopFramework\n"
        << "  rate: -1\n"
        << "  outputs: [\n"
        << "    signal Out { domain: TestDomain type: Real }\n"
        << "  ]\n"
        << "  domainFunctionCode: ''\n"
        << "}\n\n"
        << "5.0 + 7.0 >> Out;\n";
  }

  // 1. First compile: Cold compile (cache miss, saves .obj and .bc)
  auto t0 = std::chrono::high_resolution_clock::now();
  {
    strd::StrideEnvironment env;
    ASSERT_TRUE(env.generateIr(sourceFile.generic_string()));
    ASSERT_TRUE(env.compileInMemory());

    auto sym = env.getFunction("TestDomain_process");
    ASSERT_TRUE((bool)sym);
    auto *func = sym->toPtr<void (*)(double *)>();
    double outVal = 0.0;
    func(&outVal);
    EXPECT_DOUBLE_EQ(outVal, 12.0);
  }
  auto t1 = std::chrono::high_resolution_clock::now();
  double coldMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

  // Verify .obj and .bc files were written to .strdcache
  auto cacheDir =
      strd::CacheManager::instance().resolveCacheDirForSource(sourceFile);
  bool foundObj = false, foundBc = false;
  size_t objSize = 0, bcSize = 0;
  std::string objFileName, bcFileName;
  for (const auto &entry : std::filesystem::directory_iterator(cacheDir)) {
    if (entry.path().extension() == ".obj") {
      foundObj = true;
      objSize = entry.file_size();
      objFileName = entry.path().filename().string();
    } else if (entry.path().extension() == ".bc") {
      foundBc = true;
      bcSize = entry.file_size();
      bcFileName = entry.path().filename().string();
    }
  }

  EXPECT_TRUE(foundObj);
  EXPECT_TRUE(foundBc);
  EXPECT_GT(objSize, 0u);
  EXPECT_GT(bcSize, 0u);

  // 2. Second compile: Warm compile (hits .scache AND .obj)
  auto t2 = std::chrono::high_resolution_clock::now();
  {
    strd::StrideEnvironment env;
    ASSERT_TRUE(env.generateIr(sourceFile.generic_string()));
    ASSERT_TRUE(env.compileInMemory());

    auto sym = env.getFunction("TestDomain_process");
    ASSERT_TRUE((bool)sym);
    auto *func = sym->toPtr<void (*)(double *)>();
    double outVal = 0.0;
    func(&outVal);
    EXPECT_DOUBLE_EQ(outVal, 12.0);
  }
  auto t3 = std::chrono::high_resolution_clock::now();
  double warmMs = std::chrono::duration<double, std::milli>(t3 - t2).count();

  std::cout << "\n======================================================\n";
  std::cout << " [COMPILED OBJECT CACHE TEST & BENCHMARK]\n";
  std::cout << " .obj Cache File: " << objFileName << " (" << objSize
            << " bytes)\n";
  std::cout << " .bc  Cache File: " << bcFileName << " (" << bcSize
            << " bytes)\n";
  std::cout << " Cold Compile Time (Full IR + O2 Opt + MC Gen): " << coldMs
            << " ms\n";
  std::cout << " Warm Compile Time (Cached AST + Cached .obj):   " << warmMs
            << " ms\n";
  std::cout << " End-to-End Speedup:                           "
            << (coldMs / (warmMs > 0.0 ? warmMs : 0.001)) << "x faster\n";
  std::cout << "======================================================\n"
            << std::endl;
}

TEST(StrideEnvironmentTest, MultiVersionJitBinaryCoexistence) {
  strd::test::ScopedCacheEnable cacheGuard;

  std::filesystem::path tempDir = cacheGuard.tempDir() / "multi_version_test";
  std::filesystem::create_directories(tempDir);
  std::filesystem::path sourceFile = tempDir / "Compute.stride";

  {
    std::ofstream out(sourceFile);
    out << "_domainDefinition TestDomain {\n"
        << "  framework: _DesktopFramework\n"
        << "  rate: -1\n"
        << "  outputs: [\n"
        << "    signal Out { domain: TestDomain type: Real }\n"
        << "  ]\n"
        << "  domainFunctionCode: ''\n"
        << "}\n\n"
        << "20.0 + 22.0 >> Out;\n";
  }

  uint64_t hashV1 = 0xA1A1B2B2C3C3D4D4ULL;
  uint64_t hashV2 = 0xE5E5F6F607071818ULL;

  // 1. Compile under Compiler Version 1
  CacheManager::TestAccess::setCompilerBuildHashOverride(hashV1);
  {
    strd::StrideEnvironment envV1;
    ASSERT_TRUE(envV1.generateIr(sourceFile.generic_string()));
    ASSERT_TRUE(envV1.compileInMemory());

    auto sym = envV1.getFunction("TestDomain_process");
    ASSERT_TRUE((bool)sym);
    auto *func = sym->toPtr<void (*)(double *)>();
    double outVal = 0.0;
    func(&outVal);
    EXPECT_DOUBLE_EQ(outVal, 42.0);
  }

  // Verify .obj file was written to V1's version partition
  auto cacheDirV1 =
      strd::CacheManager::instance().resolveCacheDirForSource(sourceFile);
  EXPECT_NE(cacheDirV1.string().find("b_a1a1b2b2c3c3d4d4"), std::string::npos);
  bool foundObjV1 = false;
  for (const auto &entry : std::filesystem::directory_iterator(cacheDirV1)) {
    if (entry.path().extension() == ".obj") {
      foundObjV1 = true;
    }
  }
  EXPECT_TRUE(foundObjV1);

  // 2. Compile under Compiler Version 2
  CacheManager::TestAccess::setCompilerBuildHashOverride(hashV2);
  {
    strd::StrideEnvironment envV2;
    ASSERT_TRUE(envV2.generateIr(sourceFile.generic_string()));
    ASSERT_TRUE(envV2.compileInMemory());

    auto sym = envV2.getFunction("TestDomain_process");
    ASSERT_TRUE((bool)sym);
    auto *func = sym->toPtr<void (*)(double *)>();
    double outVal = 0.0;
    func(&outVal);
    EXPECT_DOUBLE_EQ(outVal, 42.0);
  }

  // Verify .obj file was written to V2's version partition
  auto cacheDirV2 =
      strd::CacheManager::instance().resolveCacheDirForSource(sourceFile);
  EXPECT_NE(cacheDirV2.string().find("b_e5e5f6f607071818"), std::string::npos);
  bool foundObjV2 = false;
  for (const auto &entry : std::filesystem::directory_iterator(cacheDirV2)) {
    if (entry.path().extension() == ".obj") {
      foundObjV2 = true;
    }
  }
  EXPECT_TRUE(foundObjV2);

  // 3. Switch BACK to Compiler Version 1: verify V1's cache is still intact and hits!
  CacheManager::TestAccess::setCompilerBuildHashOverride(hashV1);
  size_t hitsBefore = CacheManager::instance().getStats().hits;
  {
    strd::StrideEnvironment envV1Again;
    ASSERT_TRUE(envV1Again.generateIr(sourceFile.generic_string()));
    ASSERT_TRUE(envV1Again.compileInMemory());

    auto sym = envV1Again.getFunction("TestDomain_process");
    ASSERT_TRUE((bool)sym);
    auto *func = sym->toPtr<void (*)(double *)>();
    double outVal = 0.0;
    func(&outVal);
    EXPECT_DOUBLE_EQ(outVal, 42.0);
  }
  size_t hitsAfter = CacheManager::instance().getStats().hits;
  EXPECT_GT(hitsAfter, hitsBefore);

  // 4. Switch back to Compiler Version 2: verify V2's cache is also still intact and hits!
  CacheManager::TestAccess::setCompilerBuildHashOverride(hashV2);
  size_t hitsBeforeV2 = CacheManager::instance().getStats().hits;
  {
    strd::StrideEnvironment envV2Again;
    ASSERT_TRUE(envV2Again.generateIr(sourceFile.generic_string()));
    ASSERT_TRUE(envV2Again.compileInMemory());

    auto sym = envV2Again.getFunction("TestDomain_process");
    ASSERT_TRUE((bool)sym);
    auto *func = sym->toPtr<void (*)(double *)>();
    double outVal = 0.0;
    func(&outVal);
    EXPECT_DOUBLE_EQ(outVal, 42.0);
  }
  size_t hitsAfterV2 = CacheManager::instance().getStats().hits;
  EXPECT_GT(hitsAfterV2, hitsBeforeV2);

  CacheManager::TestAccess::clearCompilerBuildHashOverride();
}

// ============================================================================
// Feature Toggle API Tests
// ============================================================================

TEST(StrideEnvironmentTest, FeatureToggleStandalone) {
  strd::StrideEnvironment env;
  EXPECT_FALSE(env.isFeatureEnabled("AudioEffects"));

  auto err = env.enableFeature("AudioEffects");
  EXPECT_FALSE((bool)err);
  EXPECT_TRUE(env.isFeatureEnabled("AudioEffects"));

  env.disableFeature("AudioEffects");
  EXPECT_FALSE(env.isFeatureEnabled("AudioEffects"));

  env.unsetFeature("AudioEffects");
  EXPECT_FALSE(env.isFeatureEnabled("AudioEffects"));
}

TEST(StrideEnvironmentTest, FeatureToggleExclusiveChoice) {
  strd::StrideEnvironment env;

  // Initially none enabled
  EXPECT_FALSE(env.isFeatureEnabled("Pico"));
  EXPECT_FALSE(env.isFeatureEnabled("Pico::RT2030"));
  EXPECT_FALSE(env.isFeatureEnabled("Pico::RT2250"));
  EXPECT_EQ(env.getActiveVariant("Pico"), "");

  // Set RT2030
  auto err = env.setFeatureChoice("Pico", "RT2030");
  EXPECT_FALSE((bool)err);
  EXPECT_TRUE(env.isFeatureEnabled("Pico"));
  EXPECT_TRUE(env.isFeatureEnabled("Pico::RT2030"));
  EXPECT_FALSE(env.isFeatureEnabled("Pico::RT2250"));
  EXPECT_EQ(env.getActiveVariant("Pico"), "RT2030");

  // Attempting to overwrite with RT2250 without unset must fail with error
  auto conflictErr = env.setFeatureChoice("Pico", "RT2250");
  EXPECT_TRUE((bool)conflictErr);
  std::string errMsg = llvm::toString(std::move(conflictErr));
  EXPECT_NE(errMsg.find("Feature conflict"), std::string::npos);
  EXPECT_EQ(env.getActiveVariant("Pico"), "RT2030");

  // Setting the same active variant is idempotent
  auto sameErr = env.setFeatureChoice("Pico", "RT2030");
  EXPECT_FALSE((bool)sameErr);

  // After unsetting choice, setting RT2250 succeeds
  env.unsetFeatureChoice("Pico");
  EXPECT_FALSE(env.isFeatureEnabled("Pico"));
  EXPECT_EQ(env.getActiveVariant("Pico"), "");

  auto newErr = env.enableFeature("Pico::RT2250");
  EXPECT_FALSE((bool)newErr);
  EXPECT_TRUE(env.isFeatureEnabled("Pico"));
  EXPECT_TRUE(env.isFeatureEnabled("Pico::RT2250"));
  EXPECT_FALSE(env.isFeatureEnabled("Pico::RT2030"));
  EXPECT_EQ(env.getActiveVariant("Pico"), "RT2250");
}

TEST(StrideEnvironmentTest, FeatureToggleBulkConfiguration) {
  strd::StrideEnvironment env;

  std::vector<std::string> featureList = {
      "AudioEffects",
      "Pico::RT2030",
      "!Profiling"
  };

  auto err = env.setFeatures(featureList);
  EXPECT_FALSE((bool)err);

  EXPECT_TRUE(env.isFeatureEnabled("AudioEffects"));
  EXPECT_TRUE(env.isFeatureEnabled("Pico"));
  EXPECT_TRUE(env.isFeatureEnabled("Pico::RT2030"));
  EXPECT_FALSE(env.isFeatureEnabled("Profiling"));

  env.clearFeatures();
  EXPECT_FALSE(env.isFeatureEnabled("AudioEffects"));
  EXPECT_FALSE(env.isFeatureEnabled("Pico"));
  EXPECT_EQ(env.getActiveVariant("Pico"), "");
}

TEST(StrideEnvironmentTest, FeatureToggleEndToEndASTPreparation) {
  strd::StrideEnvironment env;
  std::string source =
      "feature Pico {\n"
      "  variants: [ RT2030, RT2250 ]\n"
      "  default: RT2030\n"
      "}\n"
      "@with(Pico::RT2030)\n"
      "signal BufferSize { default: 256 }\n"
      "@with(Pico::RT2250)\n"
      "signal BufferSize { default: 1024 }\n";
  auto tempPath = std::filesystem::temp_directory_path() / "test_features_jit.stride";
  {
    std::ofstream ofs(tempPath);
    ofs << source;
  }
  {
    auto tree = AST::parseFile(tempPath.string().c_str());
    ASSERT_TRUE(tree != nullptr);
    ASSERT_TRUE(env.prepareTree(tree));
    int count = 0;
    for (const auto &c : tree->getChildren()) {
      if (c && c->getNodeType() == AST::Declaration) {
        auto d = std::static_pointer_cast<DeclarationNode>(c);
        if (d->getName() == "BufferSize") {
          count++;
          auto val = std::static_pointer_cast<ValueNode>(d->getPropertyValue("default"));
          EXPECT_EQ(val->toReal(), 256.0);
        }
      }
    }
    EXPECT_EQ(count, 1);
  }
  {
    env.clearFeatures();
    auto err = env.enableFeature("Pico::RT2250");
    ASSERT_FALSE((bool)err);
    auto tree = AST::parseFile(tempPath.string().c_str());
    ASSERT_TRUE(tree != nullptr);
    ASSERT_TRUE(env.prepareTree(tree));
    int count = 0;
    for (const auto &c : tree->getChildren()) {
      if (c && c->getNodeType() == AST::Declaration) {
        auto d = std::static_pointer_cast<DeclarationNode>(c);
        if (d->getName() == "BufferSize") {
          count++;
          auto val = std::static_pointer_cast<ValueNode>(d->getPropertyValue("default"));
          EXPECT_EQ(val->toReal(), 1024.0);
        }
      }
    }
    EXPECT_EQ(count, 1);
  }
  std::filesystem::remove(tempPath);
}

TEST(StrideEnvironmentTest, FeatureToggleCompoundExpressionsEndToEnd) {
  strd::StrideEnvironment env;
  std::string source =
      "feature HardwareSPI\n"
      "feature FastClock\n"
      "@with(HardwareSPI && !FastClock)\n"
      "signal Rate { default: 100 }\n"
      "@with(HardwareSPI && FastClock)\n"
      "signal Rate { default: 400 }\n"
      "@with(!HardwareSPI)\n"
      "signal Rate { default: 10 }\n";
  auto tempPath = std::filesystem::temp_directory_path() / "test_expr_jit.stride";
  {
    std::ofstream ofs(tempPath);
    ofs << source;
  }
  // 1. HardwareSPI && FastClock => 400
  {
    env.clearFeatures();
    auto err = env.setFeatures({"HardwareSPI", "FastClock"});
    ASSERT_FALSE((bool)err);
    auto tree = AST::parseFile(tempPath.string().c_str());
    ASSERT_TRUE(tree != nullptr);
    ASSERT_TRUE(env.prepareTree(tree));
    int count = 0;
    for (const auto &c : tree->getChildren()) {
      if (c && c->getNodeType() == AST::Declaration) {
        auto d = std::static_pointer_cast<DeclarationNode>(c);
        if (d->getName() == "Rate") {
          count++;
          auto val = std::static_pointer_cast<ValueNode>(d->getPropertyValue("default"));
          EXPECT_EQ(val->toReal(), 400.0);
        }
      }
    }
    EXPECT_EQ(count, 1);
  }
  // 2. HardwareSPI only => 100
  {
    env.clearFeatures();
    auto err = env.setFeatures({"HardwareSPI"});
    ASSERT_FALSE((bool)err);
    auto tree = AST::parseFile(tempPath.string().c_str());
    ASSERT_TRUE(tree != nullptr);
    ASSERT_TRUE(env.prepareTree(tree));
    int count = 0;
    for (const auto &c : tree->getChildren()) {
      if (c && c->getNodeType() == AST::Declaration) {
        auto d = std::static_pointer_cast<DeclarationNode>(c);
        if (d->getName() == "Rate") {
          count++;
          auto val = std::static_pointer_cast<ValueNode>(d->getPropertyValue("default"));
          EXPECT_EQ(val->toReal(), 100.0);
        }
      }
    }
    EXPECT_EQ(count, 1);
  }
  // 3. No features => 10
  {
    env.clearFeatures();
    auto tree = AST::parseFile(tempPath.string().c_str());
    ASSERT_TRUE(tree != nullptr);
    ASSERT_TRUE(env.prepareTree(tree));
    int count = 0;
    for (const auto &c : tree->getChildren()) {
      if (c && c->getNodeType() == AST::Declaration) {
        auto d = std::static_pointer_cast<DeclarationNode>(c);
        if (d->getName() == "Rate") {
          count++;
          auto val = std::static_pointer_cast<ValueNode>(d->getPropertyValue("default"));
          EXPECT_EQ(val->toReal(), 10.0);
        }
      }
    }
    EXPECT_EQ(count, 1);
  }
  std::filesystem::remove(tempPath);
}

// ============================================================================
// Multi-Domain Tests
// ============================================================================

TEST(MultiDomainTest, DisjointDomainsCrossAccessRejected) {
  strd::StrideEnvironment env;
  auto tree = AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR "domain_cross_disjoint.stride");
  ASSERT_TRUE(tree != nullptr);

  CodeValidator validator(tree);
  auto errors = validator.getErrors();
  bool foundInvalidAccess = false;
  for (const auto &err : errors) {
    if (err.type == LangError::InvalidCrossDomainAccess) {
      foundInvalidAccess = true;
      EXPECT_EQ(err.errorTokens.size(), 3);
      if (err.errorTokens.size() >= 3) {
        EXPECT_EQ(err.errorTokens[0], "SigA");
        EXPECT_EQ(err.errorTokens[1], "DomA");
        EXPECT_EQ(err.errorTokens[2], "DomB");
      }
    }
  }
  EXPECT_TRUE(foundInvalidAccess);
}

// With validation on (as stride compile runs), valid programs the validator
// used to reject compile: reads in a module or reaction of signals whose
// domain comes from a port, buffer capacities and Buffer:: constants, a
// list allowed as _Any, format: on a platform module, terminateWhen on a
// reaction, and a signal written only by a state.
TEST(MultiDomainTest, ValidatedValidProgramsCompile) {
  for (const char *file :
       {"buffer_trigger.stride", "buffer_sliding_window_hop.stride",
        "buffer_dma_pingpong.stride", "buffer_frame_copy.stride",
        "loop_simple.stride", "reaction_in_reaction.stride",
        "compile_check.stride", "StringsTest.stride",
        "reaction_terminate_when.stride",
        "domain_pre_post_subdomains.stride", "sensor_dsp.stride"}) {
    strd::StrideEnvironment env;
    env.setValidate(true);
    EXPECT_TRUE(env.generateIr(std::string(STRIDEJIT_TESTS_SOURCE_DIR) + file))
        << file;
  }
}

// And a program with a mistake the code generator would compile past (a
// reset trigger that doesn't exist) fails.
TEST(MultiDomainTest, ValidationRejectsUndeclaredReset) {
  strd::StrideEnvironment env;
  env.setValidate(true);
  EXPECT_FALSE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_undeclared_reset.stride"));
  strd::StrideEnvironment unvalidated;
  unvalidated.setValidate(false);
  EXPECT_TRUE(unvalidated.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_undeclared_reset.stride"));
}

// Validation is on unless turned off, for the JIT as for stride compile
TEST(MultiDomainTest, ValidationIsOnByDefault) {
  strd::StrideEnvironment env;
  EXPECT_TRUE(env.isValidating());
  EXPECT_FALSE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "loop_undeclared_reset.stride"));
}

// ============================================================================
// Host functions: the C functions platformModules call
// ============================================================================

namespace {
// Not exported: registering it is what makes it callable
int32_t hostTriple(int32_t value) { return 3 * value; }
} // namespace

TEST(HostFunctionTest, SignatureFromCppType) {
  using T = strd::HostFunctionSignature::Type;
  auto signature = strd::HostFunctionSignature::of(&hostTriple);
  EXPECT_EQ(signature.result, T::I32);
  ASSERT_EQ(signature.params.size(), 1u);
  EXPECT_EQ(signature.params[0], T::I32);
  EXPECT_EQ(signature.toString(), "int32_t(int32_t)");
  auto other = strd::HostFunctionSignature::of(
      static_cast<bool (*)(double, const char *, uint8_t)>(nullptr));
  EXPECT_EQ(other.toString(), "bool(double, void *, int8_t)");
}

// A registered host function whose type matches the declaration is bound
// and called
TEST(HostFunctionTest, MatchingSignatureCompilesAndRuns) {
  strd::StrideEnvironment env;
  env.registerHostFunction("__stride_test_host_triple", &hostTriple);
  ASSERT_TRUE(
      env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "host_function_match.stride"));
  ASSERT_TRUE(env.compileInMemory());
  EXPECT_TRUE(env.uncheckedHostFunctions().empty());
  auto statePtr = env.allocateSharedState("RootDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};
  env.invoke("RootDomain_process", args);
  EXPECT_EQ(env.getStateVar<int32_t>(statePtr.get(), "Out", std::nullopt,
                                     "RootDomain")
                .value_or(-1),
            15);
}

// A declaration that disagrees with the host function's type fails before
// linking, naming the platformModule and both signatures
TEST(HostFunctionTest, MismatchedSignatureFails) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment env;
  env.registerHostFunction("__stride_test_host_triple", &hostTriple);
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                             "host_function_mismatch.stride"));
  EXPECT_FALSE(env.compileInMemory());
  const std::string logs = strd::Logger::getBufferedOutput();
  EXPECT_NE(logs.find("platformModule __HostTripleAsSwitch calls "
                      "__stride_test_host_triple as bool(int32_t), but the "
                      "host function is int32_t(int32_t)"),
            std::string::npos)
      << logs;
  EXPECT_NE(logs.find("host_function_mismatch.stride:5"), std::string::npos)
      << logs;
}

// IR types written in a template must agree with the inputs and outputs,
// which are what the call is made with
TEST(HostFunctionTest, TemplateTypesMustMatchDeclaration) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment env;
  EXPECT_FALSE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                              "template_types_mismatch.stride"));
  const std::string logs = strd::Logger::getBufferedOutput();
  EXPECT_NE(logs.find("template_types_mismatch.stride:4: platformModule "
                      "__HostTripleAsSwitch: its processing returns i32, but "
                      "the outputs declare i1"),
            std::string::npos)
      << logs;
}

// The C prototypes of the platform functions a program calls, for a
// target's C runtime to be compiled against: exact types under the
// compiler's own names (no system header), a Switch as a C bool
TEST(HostFunctionTest, PlatformPrototypes) {
  strd::StrideEnvironment env;
  ASSERT_TRUE(
      env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "host_function_match.stride"));
  const std::string header = env.platformPrototypes();
  EXPECT_NE(header.find("__INT32_TYPE__ "
                        "__stride_test_host_triple(__INT32_TYPE__);"),
            std::string::npos)
      << header;
  EXPECT_EQ(header.find("#include"), std::string::npos) << header;
  EXPECT_NE(header.find("#define STRIDE_C_BOOL _Bool"), std::string::npos)
      << header;
}

// The JIT's own runtime functions are registered, so they are checked too
TEST(HostFunctionTest, BuiltinsAreChecked) {
  strd::StrideEnvironment env;
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "StringsTest.stride"));
  ASSERT_TRUE(env.compileInMemory());
  EXPECT_TRUE(env.hostFunctions().count("__stride_rt_string_store"));
  for (const auto &name : env.uncheckedHostFunctions()) {
    EXPECT_NE(name.rfind("__stride_rt_", 0), 0u) << name;
  }
}

TEST(MultiDomainTest, CrossDomainSignalReadSharedMemory) {
  strd::StrideEnvironment env;
  auto tree = AST::parseFile(STRIDEJIT_TESTS_SOURCE_DIR "domain_cross_read.stride");
  ASSERT_TRUE(tree != nullptr);

  // Validate that cross-domain read with common ancestor is accepted
  CodeValidator validator(tree);
  for (const auto &err : validator.getErrors()) {
    EXPECT_NE(err.type, LangError::InvalidCrossDomainAccess);
  }

  // Generate IR and compile
  ASSERT_TRUE(env.generateIr(tree));
  ASSERT_TRUE(env.compileInMemory());

  // Global shared memory pointers
  auto *produceVal = env.getGlobal<int32_t>("ProduceVal");
  auto *consumeVal = env.getGlobal<int32_t>("ConsumeVal");
  ASSERT_TRUE(produceVal != nullptr);
  ASSERT_TRUE(consumeVal != nullptr);

  // Initialize domains
  auto initProduceSym = env.getFunction("ProduceDomain_init");
  auto initConsumeSym = env.getFunction("ConsumeDomain_init");
  ASSERT_TRUE((bool)initProduceSym);
  ASSERT_TRUE((bool)initConsumeSym);
  auto *initProduce = initProduceSym->toPtr<void (*)()>();
  auto *initConsume = initConsumeSym->toPtr<void (*)()>();
  initProduce();
  initConsume();

  EXPECT_EQ(*produceVal, 10);
  EXPECT_EQ(*consumeVal, 0);

  // Get process functions
  auto procProduceSym = env.getFunction("ProduceDomain_process");
  auto procConsumeSym = env.getFunction("ConsumeDomain_process");
  ASSERT_TRUE((bool)procProduceSym);
  ASSERT_TRUE((bool)procConsumeSym);
  auto *procProduce = procProduceSym->toPtr<void (*)()>();
  auto *procConsume = procConsumeSym->toPtr<void (*)()>();

  // Process ConsumeDomain: should read ProduceVal (10) + 5 => ConsumeVal becomes 15
  procConsume();
  EXPECT_EQ(*consumeVal, 15);
  EXPECT_EQ(*produceVal, 10);

  // Process ProduceDomain: ProduceVal + 1 => ProduceVal becomes 11
  procProduce();
  EXPECT_EQ(*produceVal, 11);
  EXPECT_EQ(*consumeVal, 15);

  // Process ConsumeDomain again: reads updated ProduceVal (11) + 5 => ConsumeVal becomes 16
  procConsume();
  EXPECT_EQ(*consumeVal, 16);
  EXPECT_EQ(*produceVal, 11);

  // Process ProduceDomain two more times: 11 -> 12 -> 13
  procProduce();
  procProduce();
  EXPECT_EQ(*produceVal, 13);

  // Process ConsumeDomain: 13 + 5 => 18
  procConsume();
  EXPECT_EQ(*consumeVal, 18);
}

TEST(MultiDomainTest, ParentTickedSynchronousSubdomains) {
  strd::StrideEnvironment env;
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                             "domain_parent_ticked_rate.stride"));
  ASSERT_TRUE(env.compileInMemory());

  auto *parentCount = env.getGlobal<int32_t>("ParentCount");
  auto *subDiv4Count = env.getGlobal<int32_t>("SubDiv4Count");
  auto *subDiv4LastParent = env.getGlobal<int32_t>("SubDiv4LastParent");
  auto *subMul2Count = env.getGlobal<int32_t>("SubMul2Count");
  ASSERT_NE(parentCount, nullptr);
  ASSERT_NE(subDiv4Count, nullptr);
  ASSERT_NE(subDiv4LastParent, nullptr);
  ASSERT_NE(subMul2Count, nullptr);

  auto initParentSym = env.getFunction("ParentDomain_init");
  auto procParentSym = env.getFunction("ParentDomain_process");
  ASSERT_TRUE((bool)initParentSym);
  ASSERT_TRUE((bool)procParentSym);
  auto *initParent = initParentSym->toPtr<void (*)()>();
  auto *procParent = procParentSym->toPtr<void (*)()>();

  // ParentDomain_init also initializes its parent-ticked subdomains
  initParent();
  EXPECT_EQ(*parentCount, 0);
  EXPECT_EQ(*subDiv4Count, 0);
  EXPECT_EQ(*subDiv4LastParent, 0);
  EXPECT_EQ(*subMul2Count, 0);

  // Tick 0: ParentCount -> 1, SubDiv4Domain runs on tick 0 (count -> 1, lastParent -> 1), SubMul2Domain runs 2x (count -> 2)
  procParent();
  EXPECT_EQ(*parentCount, 1);
  EXPECT_EQ(*subDiv4Count, 1);
  EXPECT_EQ(*subDiv4LastParent, 1);
  EXPECT_EQ(*subMul2Count, 2);

  // Ticks 1, 2, 3: SubDiv4Domain does not run; SubMul2Domain runs 2x per parent tick
  for (int t = 1; t <= 3; ++t) {
    procParent();
    EXPECT_EQ(*parentCount, t + 1);
    EXPECT_EQ(*subDiv4Count, 1);
    EXPECT_EQ(*subDiv4LastParent, 1);
    EXPECT_EQ(*subMul2Count, (t + 1) * 2);
  }

  // Tick 4: SubDiv4Domain runs again (count -> 2, lastParent -> 5)
  procParent();
  EXPECT_EQ(*parentCount, 5);
  EXPECT_EQ(*subDiv4Count, 2);
  EXPECT_EQ(*subDiv4LastParent, 5);
  EXPECT_EQ(*subMul2Count, 10);
}

TEST(MultiDomainTest, ParentTickedReactiveTriggerSubdomains) {
  strd::StrideEnvironment env;
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                             "domain_parent_ticked_trigger.stride"));
  ASSERT_TRUE(env.compileInMemory());

  auto *sampleIn = env.getGlobal<int32_t>("SampleIn");
  auto *fireSub = env.getGlobal<bool>("FireSub");
  auto *switchSubCount = env.getGlobal<int32_t>("SwitchSubCount");
  auto *switchSubCaptured = env.getGlobal<int32_t>("SwitchSubCaptured");
  auto *bufSubCount = env.getGlobal<int32_t>("BufSubCount");
  auto *capturedFrame = env.getGlobal<int32_t>("CapturedFrame");
  ASSERT_NE(sampleIn, nullptr);
  ASSERT_NE(fireSub, nullptr);
  ASSERT_NE(switchSubCount, nullptr);
  ASSERT_NE(switchSubCaptured, nullptr);
  ASSERT_NE(bufSubCount, nullptr);
  ASSERT_NE(capturedFrame, nullptr);

  auto initParentSym = env.getFunction("ParentDomain_init");
  auto procParentSym = env.getFunction("ParentDomain_process");
  ASSERT_TRUE((bool)initParentSym);
  ASSERT_TRUE((bool)procParentSym);
  auto *initParent = initParentSym->toPtr<void (*)()>();
  auto *procParent = procParentSym->toPtr<void (*)()>();

  initParent();
  EXPECT_EQ(*switchSubCount, 0);
  EXPECT_EQ(*bufSubCount, 0);

  // Sample 1: no trigger, buffer has 1/4 samples
  *sampleIn = 10;
  *fireSub = false;
  procParent();
  EXPECT_EQ(*switchSubCount, 0);
  EXPECT_EQ(*bufSubCount, 0);

  // Sample 2: trigger FireSub -> SwitchTriggeredSub runs once and FireSub auto-clears
  *sampleIn = 20;
  *fireSub = true;
  procParent();
  EXPECT_EQ(*switchSubCount, 1);
  EXPECT_EQ(*switchSubCaptured, 20);
  EXPECT_FALSE(*fireSub);
  EXPECT_EQ(*bufSubCount, 0);

  // Sample 3: FireSub stays false, buffer has 3/4 samples
  *sampleIn = 30;
  procParent();
  EXPECT_EQ(*switchSubCount, 1);
  EXPECT_EQ(*bufSubCount, 0);

  // Sample 4: WinBuf reaches frameSize=4 -> WinBuf.ready triggers BufferTriggeredSub
  *sampleIn = 40;
  procParent();
  EXPECT_EQ(*bufSubCount, 1);
  EXPECT_EQ(capturedFrame[0], 10);
  EXPECT_EQ(capturedFrame[1], 20);
  EXPECT_EQ(capturedFrame[2], 30);
  EXPECT_EQ(capturedFrame[3], 40);

  // Sample 5: hop=2 (1/2 samples since last frame), BufferTriggeredSub does not run
  *sampleIn = 50;
  procParent();
  EXPECT_EQ(*bufSubCount, 1);

  // Sample 6: hop=2 (2/2 samples since last frame) -> BufferTriggeredSub runs again with [30, 40, 50, 60]
  *sampleIn = 60;
  procParent();
  EXPECT_EQ(*bufSubCount, 2);
  EXPECT_EQ(capturedFrame[0], 30);
  EXPECT_EQ(capturedFrame[1], 40);
  EXPECT_EQ(capturedFrame[2], 50);
  EXPECT_EQ(capturedFrame[3], 60);
}

// The reactive order of state_machines.md section 4
TEST(MultiDomainTest, ReactiveOrderOfATick) {
  strd::Logger::startBuffering();
  strd::StrideEnvironment env;
  const bool generated =
      env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "reactive_order.stride");
  const std::string logs = strd::Logger::getBufferedOutput();
  ASSERT_TRUE(generated) << logs;
  ASSERT_TRUE(env.compileInMemory()) << logs;

  auto global = [&](const char *name) {
    auto *value = env.getGlobal<int32_t>(name);
    EXPECT_NE(value, nullptr) << name;
    return value;
  };
  auto *go = env.getGlobal<bool>("Go");
  auto *fire = env.getGlobal<bool>("Fire");
  auto *lateTrigger = env.getGlobal<bool>("LateTrigger");
  ASSERT_NE(go, nullptr);
  ASSERT_NE(fire, nullptr);
  ASSERT_NE(lateTrigger, nullptr);
  int32_t *step = global("Step");
  int32_t *seenInReaction = global("SeenInReaction");
  int32_t *reactionRuns = global("ReactionRuns");
  int32_t *seenBelow = global("SeenBelow");
  int32_t *triggerRuns = global("TriggerRuns");
  int32_t *triggerBelowRuns = global("TriggerBelowRuns");
  int32_t *switchRuns = global("SwitchRuns");
  int32_t *switchRunStep = global("SwitchRunStep");
  int32_t *firstRuns = global("FirstRuns");
  int32_t *firstSawStep = global("FirstSawStep");
  int32_t *secondRuns = global("SecondRuns");
  int32_t *secondSawFirst = global("SecondSawFirst");
  ASSERT_FALSE(::testing::Test::HasFailure());

  auto init = env.getFunction("OrderTick_init");
  auto process = env.getFunction("OrderTick_process");
  ASSERT_TRUE((bool)init);
  ASSERT_TRUE((bool)process);
  init->toPtr<void (*)()>()();
  auto tick = process->toPtr<void (*)()>();

  // Tick 1: Go is on, so Record runs where its stream is
  *go = true;
  tick();
  EXPECT_EQ(*step, 1);
  EXPECT_EQ(*seenInReaction, 1) << "the reaction sees the streams above it";
  EXPECT_EQ(*reactionRuns, 1);
  EXPECT_EQ(*seenBelow, 1) << "the streams below see the reaction's writes";
  *go = false;

  // Tick 2: a stream below the reactions turns LateTrigger and LateSwitch on
  tick();
  EXPECT_EQ(*triggerBelowRuns, 1)
      << "the trigger is on for the streams below the one that sets it";
  EXPECT_EQ(*triggerRuns, 0);
  EXPECT_EQ(*switchRuns, 0);
  EXPECT_FALSE(*lateTrigger) << "a trigger is off at the end of its tick";

  // Tick 3: the trigger was cleared, so its reaction never ran; the switch
  // is still on, so its reaction runs a tick late. Fire turns on, and both
  // subdomains run after the parent's streams, in declaration order.
  tick();
  EXPECT_EQ(*triggerRuns, 0)
      << "a reaction above the stream that sets its trigger never runs";
  EXPECT_EQ(*switchRuns, 1);
  EXPECT_EQ(*switchRunStep, 3) << "with a switch it runs a tick late";
  EXPECT_EQ(*firstRuns, 1);
  EXPECT_EQ(*secondRuns, 1);
  EXPECT_EQ(*firstSawStep, 3) << "a subdomain sees the parent's tick";
  EXPECT_EQ(*secondSawFirst, 1) << "FirstSub, declared first, runs first";
  EXPECT_FALSE(*fire);

  tick();
  EXPECT_EQ(*firstRuns, 1) << "the trigger fired once";
  EXPECT_EQ(*secondRuns, 1);
  EXPECT_EQ(*triggerRuns, 0);
  EXPECT_EQ(*triggerBelowRuns, 1);
}

TEST(MultiDomainTest, PreAndPostSubdomainsOrdering) {
  strd::StrideEnvironment env;
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                             "domain_pre_post_subdomains.stride"));
  ASSERT_TRUE(env.compileInMemory());

  auto *postBStep = env.getGlobal<int32_t>("PostBStep");
  ASSERT_NE(postBStep, nullptr);

  auto statePtr = env.allocateSharedState("ParentDomain");
  ASSERT_NE(statePtr.get(), nullptr);
  void *args[] = {statePtr.get()};

  env.invoke("ParentDomain_init", args);
  EXPECT_EQ(*postBStep, 0);

  // Expected execution order:
  // 1. PreSubA (1)
  // 2. PreSubB (2)
  // 3. ParentDomain stream (3)
  // 4. OrderSM stateMachine (4)
  // 5. PostSubA (5)
  // 6. PostSubB (6)
  env.invoke("ParentDomain_process", args);
  EXPECT_EQ(*postBStep, 123456);
}

TEST(MultiDomainTest, InlineSubdomainCallsInStream) {
  strd::StrideEnvironment env;
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                             "domain_inline_stream_call.stride"));
  ASSERT_TRUE(env.compileInMemory());

  auto *step1 = env.getGlobal<int32_t>("Step1");
  auto *subAStep = env.getGlobal<int32_t>("SubAStep");
  auto *step3 = env.getGlobal<int32_t>("Step3");
  auto *subBStep = env.getGlobal<int32_t>("SubBStep");
  auto *step5 = env.getGlobal<int32_t>("Step5");
  auto *condTrig = env.getGlobal<bool>("CondTrig");
  ASSERT_NE(step1, nullptr);
  ASSERT_NE(subAStep, nullptr);
  ASSERT_NE(step3, nullptr);
  ASSERT_NE(subBStep, nullptr);
  ASSERT_NE(step5, nullptr);
  ASSERT_NE(condTrig, nullptr);

  auto initParentSym = env.getFunction("ParentDomain_init");
  auto procParentSym = env.getFunction("ParentDomain_process");
  ASSERT_TRUE((bool)initParentSym);
  ASSERT_TRUE((bool)procParentSym);
  auto *initParent = initParentSym->toPtr<void (*)()>();
  auto *procParent = procParentSym->toPtr<void (*)()>();

  initParent();
  EXPECT_EQ(*step1, 0);
  EXPECT_EQ(*subBStep, 0);

  // Tick 1: CondTrig is false -> InlineSubA runs between Step1 and Step3, InlineSubB is skipped
  *condTrig = false;
  procParent();
  EXPECT_EQ(*step1, 1);
  EXPECT_EQ(*subAStep, 12);
  EXPECT_EQ(*step3, 123);
  EXPECT_EQ(*subBStep, 0);
  EXPECT_EQ(*step5, 5);

  // Tick 2: CondTrig is true -> InlineSubA and InlineSubB both run at their exact stream positions
  *condTrig = true;
  procParent();
  EXPECT_EQ(*step1, 2);
  EXPECT_EQ(*subAStep, 22);
  EXPECT_EQ(*step3, 223);
  EXPECT_EQ(*subBStep, 2234);
  EXPECT_EQ(*step5, 22345);
  EXPECT_FALSE(*condTrig);
}

TEST(MultiDomainTest, UnusedSubdomainSkipped) {
  strd::StrideEnvironment env;
  ASSERT_TRUE(env.generateIr(STRIDEJIT_TESTS_SOURCE_DIR
                             "domain_flexible_subdomains.stride"));

  // ParentDomain_init and ParentDomain_process must not call unused subdomains.
  std::string parentInitIr;
  {
    auto *fn = env.mStrideEnv.TheModule->getFunction("ParentDomain_init");
    ASSERT_NE(fn, nullptr);
    llvm::raw_string_ostream os(parentInitIr);
    fn->print(os);
  }
  std::string parentProcIr;
  {
    auto *fn = env.mStrideEnv.TheModule->getFunction("ParentDomain_process");
    ASSERT_NE(fn, nullptr);
    llvm::raw_string_ostream os(parentProcIr);
    fn->print(os);
  }
  EXPECT_EQ(parentInitIr.find("UnusedPreSub_init"), std::string::npos);
  EXPECT_EQ(parentInitIr.find("UnusedPostSub_init"), std::string::npos);
  EXPECT_EQ(parentProcIr.find("UnusedPreSub_process"), std::string::npos);
  EXPECT_EQ(parentProcIr.find("UnusedPostSub_process"), std::string::npos);

  ASSERT_TRUE(env.compileInMemory());

  auto *postStep = env.getGlobal<int32_t>("PostStep");
  ASSERT_NE(postStep, nullptr);

  auto initParentSym = env.getFunction("ParentDomain_init");
  auto procParentSym = env.getFunction("ParentDomain_process");
  ASSERT_TRUE((bool)initParentSym);
  ASSERT_TRUE((bool)procParentSym);
  auto *initParent = initParentSym->toPtr<void (*)()>();
  auto *procParent = procParentSym->toPtr<void (*)()>();

  initParent();
  EXPECT_EQ(*postStep, 0);

  // Expected order: ActivePreSub (1) -> ParentDomain (2) -> ActivePostSub (3)
  procParent();
  EXPECT_EQ(*postStep, 123);
}

} // namespace
