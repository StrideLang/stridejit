// Unit tests for pure Stride/LLVM MMIO and status intrinsics:
//   - llvm::mmio modify
//   - llvm::mmio wait
//   - llvm::mmio delay
//   - llvm::status set

#include "gtest/gtest.h"

#include <filesystem>
#include <fstream>
#include <string>

#include "stride/stridejit/strideenvironment.hpp"

#include "llvm/IR/Module.h"
#include "llvm/Support/raw_ostream.h"

namespace {

std::string dumpModuleIR(strd::StrideEnvironment &env) {
  std::string ir;
  if (env.mStrideEnv.TheModule) {
    llvm::raw_string_ostream os(ir);
    env.mStrideEnv.TheModule->print(os, nullptr);
  }
  return ir;
}

} // namespace

TEST(JitMmio, ModifyWaitDelayAndStatusSetEmitExpectedIR) {
  auto dir = std::filesystem::temp_directory_path() / "stride_jit_mmio_test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  auto filePath = dir / "mmio_test.stride";
  {
    std::ofstream out(filePath, std::ios::binary);
    out << R"(
import Mmio

switch Ok { default: off }

[0x40005400, 0xFF, 0x01] >> Mmio::Modify32();
[0x40005414, 0x01, 0x01, 0x04, 1000] >> Mmio::Wait32() >> Ok;
100 >> Mmio::DelayCycles();
16 >> Mmio::SetStatus();
)";
  }

  strd::StrideEnvironment env;
  ASSERT_TRUE(env.generateIr(filePath.string(), /*emitAllFunctions=*/true));

  const std::string ir = dumpModuleIR(env);
  ASSERT_FALSE(ir.empty());

  // llvm::mmio modify: volatile load -> clear mask -> set mask -> volatile store
  EXPECT_NE(ir.find("load volatile i32"), std::string::npos) << ir;
  EXPECT_NE(ir.find("store volatile i32"), std::string::npos) << ir;

  // llvm::mmio wait: bounded polling loop blocks and status propagation (16=Timeout, 32=IoError)
  EXPECT_NE(ir.find("mmio.wait:"), std::string::npos) << ir;
  EXPECT_NE(ir.find("mmio.wait.done:"), std::string::npos) << ir;
  EXPECT_NE(ir.find("%wait_status = phi i8"), std::string::npos) << ir;

  // llvm::mmio delay: bounded spin loop with compiler memory barrier
  EXPECT_NE(ir.find("mmio.delay:"), std::string::npos) << ir;
  EXPECT_NE(ir.find("mmio.delay.done:"), std::string::npos) << ir;
  EXPECT_NE(ir.find("asm sideeffect \"\", \"~{memory}\""), std::string::npos)
      << ir;

  // llvm::status set: ORs status bits (16) into the domain status slot
  EXPECT_NE(ir.find("or i8 %domain_status"), std::string::npos) << ir;
  EXPECT_NE(ir.find(", 16"), std::string::npos) << ir;

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}
