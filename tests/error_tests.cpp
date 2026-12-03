#include "gtest/gtest.h"
#include <cstdio>
#include <fstream>

#include "stride/stridejit/strideenvironment.hpp"
#include "llvm/Support/Error.h"

namespace {

TEST(JITErrorTest, InvalidFilePath) {
  strd::StrideEnvironment strenv;
  bool ret = strenv.generateIr("non_existent_file.stride");
  EXPECT_FALSE(ret);
}

TEST(JITErrorTest, NonExistentFunction) {
  strd::StrideEnvironment strenv;
  // We need some valid IR first to have a JIT instance
  bool ret = strenv.generateIr(STRIDEJIT_TESTS_SOURCE_DIR "passthru.stride");
  ASSERT_TRUE(ret);
  ret = strenv.compileInMemory();
  ASSERT_TRUE(ret);

  auto Sym = strenv.getFunction("NonExistentFunction");
  EXPECT_FALSE((bool)Sym);

  // Check error handling in LLVM Expected
  llvm::handleAllErrors(Sym.takeError(), [](const llvm::ErrorInfoBase &E) {
    // Successfully handled error
  });
}

TEST(JITErrorTest, SyntaxError) {
  const char *syntax_error_file = "syntax_error.stride";
  std::ofstream out(syntax_error_file);
  out << "invalid stride code syntax %%%" << std::endl;
  out.close();

  strd::StrideEnvironment strenv;
  bool ret = strenv.generateIr(syntax_error_file);
  EXPECT_FALSE(ret);

  remove(syntax_error_file);
}

// A program that parses but means nothing (a property the kind doesn't have,
// names that aren't declared) fails to compile, with each mistake reported
TEST(JITErrorTest, SemanticError) {
  const char *semantic_error_file = "semantic_error.stride";
  std::ofstream out(semantic_error_file);
  out << "module TestModule { unknown: [In >> UnknownPort >> Out;] }"
      << std::endl;
  out.close();

  strd::Logger::startBuffering();
  strd::StrideEnvironment strenv;
  EXPECT_FALSE(strenv.generateIr(semantic_error_file));
  const std::string logs = strd::Logger::getBufferedOutput();
  EXPECT_NE(logs.find("Invalid Port 'unknown' for type 'module'"),
            std::string::npos)
      << logs;
  EXPECT_NE(logs.find("Undeclared Symbol 'UnknownPort'"), std::string::npos)
      << logs;

  remove(semantic_error_file);
}

TEST(JITErrorTest, EmptyFile) {
  // Create an empty file for testing
  const char *empty_file = "empty.stride";
  std::ofstream out(empty_file);
  out.close();

  strd::StrideEnvironment strenv;
  bool ret = strenv.generateIr(empty_file);

  // If it's true, compileInMemory should likely work but getFunction will fail
  if (ret) {
    strenv.compileInMemory();
    auto Sym = strenv.getFunction("any_function");
    EXPECT_FALSE((bool)Sym);
    llvm::consumeError(Sym.takeError());
  }

  remove(empty_file);
}

} // namespace
