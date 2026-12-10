/*
    Stride is licensed under the terms of the GNU Affero General Public License
   version 3.

    Copyright (C) 2026 Andres Cabrera
    All rights reserved.

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU Affero General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Affero General Public License for more details.

    You should have received a copy of the GNU Affero General Public License
    along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#include "stride/stridejit/clockstart.hpp"

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdio>

namespace strd {

namespace {

std::string hex(uint64_t value) {
  char text[24];
  std::snprintf(text, sizeof(text), "0x%llX", (unsigned long long)value);
  return text;
}

// Whether value fits in bits, as an unsigned number.
bool fits(uint64_t value, unsigned bits) {
  return bits >= 64 || (value >> bits) == 0;
}

} // namespace

llvm::Function *emitClockStart(llvm::Module &module,
                               const std::vector<ClockOperation> &operations,
                               unsigned registerBits, std::string &error) {
  if (registerBits != 8 && registerBits != 16 && registerBits != 32 &&
      registerBits != 64) {
    error = "the clock start-up needs registerBits of 8, 16, 32 or 64, not " +
            std::to_string(registerBits);
    return nullptr;
  }
  if (module.getFunction(kClockStartSymbol)) {
    error = std::string("the module already has ") + kClockStartSymbol;
    return nullptr;
  }
  auto &ctx = module.getContext();
  llvm::Type *intPtrTy = module.getDataLayout().getIntPtrType(ctx);
  const unsigned addressBits = intPtrTy->getIntegerBitWidth();
  bool needsCounter = false;
  for (const auto &op : operations) {
    using Kind = ClockOperation::Kind;
    if (op.kind == Kind::Delay) {
      if (op.cycles < 0 || !fits(uint64_t(op.cycles), 32)) {
        error = "the clock delay (" + op.reason + ") of " +
                std::to_string(op.cycles) + " cycles doesn't fit 32 bits";
        return nullptr;
      }
      needsCounter = true;
      continue;
    }
    if (op.kind == Kind::Call) {
      if (op.function.empty()) {
        error = "a clock start-up call (" + op.reason + ") names no function";
        return nullptr;
      }
      continue;
    }
    const char *what = op.kind == Kind::Wait ? "wait" : "write";
    if (op.address < 0 || !fits(uint64_t(op.address), addressBits)) {
      error = std::string("the clock ") + what + " at " +
              hex(uint64_t(op.address)) + " (" + op.reason +
              ") is outside the " + std::to_string(addressBits) +
              "-bit address space";
      return nullptr;
    }
    const uint64_t bits = op.mask | op.value |
                          (op.kind == Kind::TimedWrite ? op.unlock : 0);
    if (!fits(bits, registerBits)) {
      error = std::string("the clock ") + what + " at " +
              hex(uint64_t(op.address)) + " (" + op.reason + ") uses bits " +
              hex(bits) + ", wider than the " +
              std::to_string(registerBits) + "-bit registers (registerBits)";
      return nullptr;
    }
  }

  auto *fnTy = llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), false);
  auto *fn = llvm::Function::Create(fnTy, llvm::GlobalValue::ExternalLinkage,
                                    kClockStartSymbol, module);
  fn->addFnAttr(llvm::Attribute::NoUnwind);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(ctx, "entry", fn));
  llvm::Type *regTy = llvm::Type::getIntNTy(ctx, registerBits);
  auto *ptrTy = llvm::PointerType::get(ctx, 0);
  // A delay counts down a volatile counter, so it can't be folded away;
  // each count takes more than one cycle, so the wait is at least as long
  // as asked.
  llvm::Type *countTy = llvm::Type::getInt32Ty(ctx);
  llvm::Value *counter =
      needsCounter ? B.CreateAlloca(countTy, nullptr, "delay") : nullptr;
  for (const auto &op : operations) {
    using Kind = ClockOperation::Kind;
    if (op.kind == Kind::Call) {
      llvm::FunctionCallee callee = module.getOrInsertFunction(op.function, fnTy);
      B.CreateCall(callee);
      continue;
    }
    if (op.kind == Kind::Delay) {
      B.CreateStore(llvm::ConstantInt::get(countTy, uint64_t(op.cycles)),
                    counter, /*isVolatile=*/true);
      auto *loop = llvm::BasicBlock::Create(ctx, "delay", fn);
      auto *count = llvm::BasicBlock::Create(ctx, "count", fn);
      auto *done = llvm::BasicBlock::Create(ctx, "delayed", fn);
      B.CreateBr(loop);
      B.SetInsertPoint(loop);
      llvm::Value *left = B.CreateLoad(countTy, counter, /*isVolatile=*/true,
                                       "left");
      B.CreateCondBr(B.CreateICmpEQ(left, llvm::ConstantInt::get(countTy, 0)),
                     done, count);
      B.SetInsertPoint(count);
      B.CreateStore(B.CreateSub(left, llvm::ConstantInt::get(countTy, 1)),
                    counter, /*isVolatile=*/true);
      B.CreateBr(loop);
      B.SetInsertPoint(done);
      continue;
    }
    llvm::Value *reg = B.CreateIntToPtr(
        llvm::ConstantInt::get(intPtrTy, uint64_t(op.address)), ptrTy, "reg");
    auto *mask = llvm::ConstantInt::get(regTy, op.mask);
    auto *value = llvm::ConstantInt::get(regTy, op.value);
    if (op.kind == Kind::TimedWrite) {
      // Two constant stores and nothing between them: the second lands
      // within a few cycles of the first.
      B.CreateStore(llvm::ConstantInt::get(regTy, op.unlock), reg,
                    /*isVolatile=*/true);
      B.CreateStore(value, reg, /*isVolatile=*/true);
    } else if (op.kind == Kind::Modify) {
      llvm::Value *old = B.CreateLoad(regTy, reg, /*isVolatile=*/true, "old");
      llvm::Value *cleared = B.CreateAnd(old, B.CreateNot(mask));
      B.CreateStore(B.CreateOr(cleared, value), reg, /*isVolatile=*/true);
    } else {
      auto *loop = llvm::BasicBlock::Create(ctx, "wait", fn);
      auto *done = llvm::BasicBlock::Create(ctx, "waited", fn);
      B.CreateBr(loop);
      B.SetInsertPoint(loop);
      llvm::Value *now = B.CreateLoad(regTy, reg, /*isVolatile=*/true, "now");
      llvm::Value *ready = B.CreateICmpEQ(B.CreateAnd(now, mask), value);
      B.CreateCondBr(ready, done, loop);
      B.SetInsertPoint(done);
    }
  }
  B.CreateRetVoid();

  std::string problems;
  llvm::raw_string_ostream stream(problems);
  if (llvm::verifyFunction(*fn, &stream)) {
    stream.flush();
    error = std::string(kClockStartSymbol) + " is not valid IR: " + problems;
    fn->eraseFromParent();
    return nullptr;
  }
  return fn;
}

} // namespace strd
