// The clock start-up the compiler emits from a device's clockSequence:
// __stride_clocks_start(), as volatile read-modify-writes and polling loops.

#include "gtest/gtest.h"

#include <string>
#include <vector>

#include "stride/stridegen/clocktree.hpp"
#include "stride/stridegen/hardwareresolver.hpp"
#include "stride/stridejit/clockstart.hpp"
#include "stride/utils/astfunctions.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/raw_ostream.h"

using namespace strd;

namespace {

// A module laid out like a 32-bit microcontroller's.
std::unique_ptr<llvm::Module> module32(llvm::LLVMContext &ctx) {
  auto m = std::make_unique<llvm::Module>("clocks", ctx);
  m->setDataLayout("e-m:e-p:32:32-i64:64-v128:64:128-a:0:32-n32-S64");
  return m;
}

std::string irOf(const llvm::Function &f) {
  std::string text;
  llvm::raw_string_ostream os(text);
  f.print(os);
  return text;
}

ClockOperation modify(int64_t address, uint64_t clear, uint64_t set) {
  ClockOperation op;
  op.kind = ClockOperation::Kind::Modify;
  op.address = address;
  op.mask = clear;
  op.value = set;
  op.reason = "test";
  return op;
}

ClockOperation wait(int64_t address, uint64_t mask, uint64_t value) {
  ClockOperation op = modify(address, mask, value);
  op.kind = ClockOperation::Kind::Wait;
  return op;
}

uint64_t constantOf(const llvm::Value *v) {
  auto *c = llvm::dyn_cast<llvm::ConstantInt>(v);
  return c ? c->getZExtValue() : ~uint64_t(0);
}

// The address a volatile access goes to: an inttoptr of a constant.
uint64_t addressOf(const llvm::Value *pointer) {
  if (auto *ce = llvm::dyn_cast<llvm::ConstantExpr>(pointer)) {
    if (ce->getOpcode() == llvm::Instruction::IntToPtr) {
      return constantOf(ce->getOperand(0));
    }
  }
  if (auto *cast = llvm::dyn_cast<llvm::IntToPtrInst>(pointer)) {
    return constantOf(cast->getOperand(0));
  }
  return ~uint64_t(0);
}

// Splits (or (and (load p), keep), set) into its parts. IRBuilder may fold
// away an and that keeps every bit or an or that sets none.
struct Access {
  const llvm::LoadInst *load = nullptr;
  uint64_t keep = ~uint64_t(0);
  uint64_t set = 0;
};

Access accessOf(const llvm::Value *v) {
  Access a;
  auto *op = llvm::dyn_cast<llvm::BinaryOperator>(v);
  if (op && op->getOpcode() == llvm::Instruction::Or) {
    a.set = constantOf(op->getOperand(1));
    v = op->getOperand(0);
    op = llvm::dyn_cast<llvm::BinaryOperator>(v);
  }
  if (op && op->getOpcode() == llvm::Instruction::And) {
    a.keep = constantOf(op->getOperand(1));
    v = op->getOperand(0);
  }
  a.load = llvm::dyn_cast<llvm::LoadInst>(v);
  return a;
}

// What the function does, read back from its IR: for each volatile store,
// a Modify of (address, cleared bits, set bits); for each loop that polls,
// a Wait of (address, mask, value).
std::vector<ClockOperation> readBack(const llvm::Function &f) {
  std::vector<ClockOperation> ops;
  for (const auto &block : f) {
    for (const auto &inst : block) {
      const auto *store = llvm::dyn_cast<llvm::StoreInst>(&inst);
      const auto *cmp = llvm::dyn_cast<llvm::ICmpInst>(&inst);
      if (!store && !cmp) {
        continue;
      }
      const llvm::Value *v =
          store ? store->getValueOperand() : cmp->getOperand(0);
      const unsigned bits = v->getType()->getIntegerBitWidth();
      const uint64_t all =
          bits >= 64 ? ~uint64_t(0) : ((uint64_t(1) << bits) - 1);
      const Access a = accessOf(v);
      EXPECT_TRUE(a.load && a.load->isVolatile()) << irOf(f);
      ClockOperation op;
      op.address =
          a.load ? int64_t(addressOf(a.load->getPointerOperand())) : -1;
      if (store) {
        EXPECT_TRUE(store->isVolatile());
        EXPECT_EQ(addressOf(store->getPointerOperand()), uint64_t(op.address));
        op.kind = ClockOperation::Kind::Modify;
        op.mask = ~a.keep & all;
        op.value = a.set;
      } else {
        EXPECT_EQ(cmp->getPredicate(), llvm::ICmpInst::ICMP_EQ);
        op.kind = ClockOperation::Kind::Wait;
        op.mask = a.keep & all;
        op.value = constantOf(cmp->getOperand(1));
      }
      ops.push_back(op);
    }
  }
  return ops;
}

} // namespace

TEST(ClockStart, Stm32F4DiscoveryRunsItsSequenceInOrder) {
  HardwareResolver resolver(ASTFunctions::getDefaultStrideRoot());
  std::string error;
  auto hw = resolver.resolve("STM32F4", "STM32F4Discovery", &error);
  ASSERT_TRUE(hw.has_value()) << error;
  const ClockTreeResult tree = evaluateClockTree(*hw);
  ASSERT_TRUE(tree.ok) << tree.error;
  const ClockStartPlan plan = planClockStart(*hw, tree);
  ASSERT_TRUE(plan.ok) << plan.error;
  ASSERT_EQ(plan.operations.size(), 13u);
  ASSERT_EQ(hw->intProperty("registerBits"), std::optional<int64_t>(32));

  llvm::LLVMContext ctx;
  auto m = module32(ctx);
  llvm::Function *f = emitClockStart(*m, plan.operations, 32, error);
  ASSERT_NE(f, nullptr) << error;
  EXPECT_EQ(f->getName(), kClockStartSymbol);
  EXPECT_FALSE(f->isDeclaration());
  EXPECT_TRUE(f->getReturnType()->isVoidTy());
  EXPECT_EQ(f->arg_size(), 0u);

  const auto back = readBack(*f);
  ASSERT_EQ(back.size(), plan.operations.size()) << irOf(*f);
  for (size_t i = 0; i < back.size(); ++i) {
    const auto &want = plan.operations[i];
    SCOPED_TRACE("operation " + std::to_string(i) + ": " + want.reason);
    EXPECT_EQ(back[i].kind, want.kind);
    EXPECT_EQ(back[i].address, want.address);
    EXPECT_EQ(back[i].mask, want.mask);
    EXPECT_EQ(back[i].value, want.value);
  }
  const std::string ir = irOf(*f);
  EXPECT_NE(ir.find("load volatile i32"), std::string::npos) << ir;
  EXPECT_NE(ir.find("store volatile i32"), std::string::npos) << ir;
}

TEST(ClockStart, RegistersTakeTheCoresWidth) {
  llvm::LLVMContext ctx;
  auto m = module32(ctx);
  std::string error;
  llvm::Function *f = emitClockStart(
      *m, {modify(0x61, 0x0F, 0x03), wait(0x61, 0x80, 0x80)}, 8, error);
  ASSERT_NE(f, nullptr) << error;
  const std::string ir = irOf(*f);
  EXPECT_NE(ir.find("store volatile i8"), std::string::npos) << ir;
  EXPECT_NE(ir.find("load volatile i8"), std::string::npos) << ir;
  EXPECT_EQ(ir.find("volatile i32"), std::string::npos) << ir;
  const auto back = readBack(*f);
  ASSERT_EQ(back.size(), 2u);
  EXPECT_EQ(back[0].mask, 0x0Fu);
  EXPECT_EQ(back[0].value, 0x03u);
  EXPECT_EQ(back[1].kind, ClockOperation::Kind::Wait);
  EXPECT_EQ(back[1].mask, 0x80u);
}

TEST(ClockStart, NoOperationsIsAnEmptyFunction) {
  llvm::LLVMContext ctx;
  auto m = module32(ctx);
  std::string error;
  llvm::Function *f = emitClockStart(*m, {}, 32, error);
  ASSERT_NE(f, nullptr) << error;
  EXPECT_TRUE(readBack(*f).empty());
}

TEST(ClockStart, RefusesWhatTheRegistersCantHold) {
  llvm::LLVMContext ctx;
  std::string error;
  {
    auto m = module32(ctx);
    EXPECT_EQ(emitClockStart(*m, {modify(0x61, 0x100, 0)}, 8, error), nullptr);
    EXPECT_NE(error.find("wider than the 8-bit registers"), std::string::npos)
        << error;
  }
  {
    auto m = module32(ctx);
    error.clear();
    EXPECT_EQ(emitClockStart(*m, {modify(0x100000000LL, 1, 1)}, 32, error),
              nullptr);
    EXPECT_NE(error.find("outside the 32-bit address space"),
              std::string::npos)
        << error;
  }
  {
    auto m = module32(ctx);
    error.clear();
    EXPECT_EQ(emitClockStart(*m, {}, 12, error), nullptr);
    EXPECT_NE(error.find("not 12"), std::string::npos) << error;
  }
  {
    auto m = module32(ctx);
    error.clear();
    ASSERT_NE(emitClockStart(*m, {}, 32, error), nullptr) << error;
    EXPECT_EQ(emitClockStart(*m, {}, 32, error), nullptr);
    EXPECT_NE(error.find("already has"), std::string::npos) << error;
  }
}

namespace {

// A module laid out like an 8-bit AVR's: 16-bit data pointers.
std::unique_ptr<llvm::Module> moduleAvr(llvm::LLVMContext &ctx) {
  auto m = std::make_unique<llvm::Module>("clocks", ctx);
  m->setDataLayout("e-P1-p:16:8-i8:8-i16:8-i32:8-i64:8-f32:8-f64:8-n8-a:8");
  return m;
}

std::vector<const llvm::StoreInst *> storesOf(const llvm::Function &f) {
  std::vector<const llvm::StoreInst *> stores;
  for (const auto &block : f) {
    for (const auto &inst : block) {
      if (auto *store = llvm::dyn_cast<llvm::StoreInst>(&inst)) {
        stores.push_back(store);
      }
    }
  }
  return stores;
}

} // namespace

// The ATmega328P's CLKPR is protected: CLKPCE alone, then the prescaler
// within 4 cycles. The Uno's sequence is one timedWrite, emitted as two
// constant stores with nothing between them.
TEST(ClockStart, AvrPrescalerIsATimedWrite) {
  HardwareResolver resolver(ASTFunctions::getDefaultStrideRoot());
  std::string error;
  auto hw = resolver.resolve("AVR", "ArduinoUno", &error);
  ASSERT_TRUE(hw.has_value()) << error;
  const ClockTreeResult tree = evaluateClockTree(*hw);
  ASSERT_TRUE(tree.ok) << tree.error;
  const ClockStartPlan plan = planClockStart(*hw, tree);
  ASSERT_TRUE(plan.ok) << plan.error;
  ASSERT_EQ(plan.operations.size(), 1u);
  const ClockOperation &op = plan.operations[0];
  EXPECT_EQ(op.kind, ClockOperation::Kind::TimedWrite);
  EXPECT_EQ(op.address, 0x61);
  EXPECT_EQ(op.unlock, 0x80u);
  EXPECT_EQ(op.value, 0u); // divide by 1
  EXPECT_EQ(op.cycles, 4);
  ASSERT_EQ(hw->intProperty("registerBits"), std::optional<int64_t>(8));

  llvm::LLVMContext ctx;
  auto m = moduleAvr(ctx);
  ClockOperation by8 = op;
  by8.value = 3; // CLKPS 0011: divide by 8
  llvm::Function *f = emitClockStart(*m, {by8}, 8, error);
  ASSERT_NE(f, nullptr) << error;
  const auto stores = storesOf(*f);
  ASSERT_EQ(stores.size(), 2u) << irOf(*f);
  for (const auto *store : stores) {
    EXPECT_TRUE(store->isVolatile());
    EXPECT_EQ(addressOf(store->getPointerOperand()), 0x61u);
    EXPECT_TRUE(store->getValueOperand()->getType()->isIntegerTy(8));
  }
  EXPECT_EQ(constantOf(stores[0]->getValueOperand()), 0x80u);
  EXPECT_EQ(constantOf(stores[1]->getValueOperand()), 3u);
  // Nothing between them, and nothing read first.
  EXPECT_EQ(stores[1]->getPrevNode(), stores[0]) << irOf(*f);
  EXPECT_EQ(irOf(*f).find("load"), std::string::npos) << irOf(*f);
}

// A delay counts a volatile counter down; a call goes to the framework's
// function; both in the plan's order.
TEST(ClockStart, DelaysAndDriverCalls) {
  llvm::LLVMContext ctx;
  auto m = module32(ctx);
  ClockOperation delay;
  delay.kind = ClockOperation::Kind::Delay;
  delay.cycles = 1000;
  delay.reason = "oscillator start-up";
  ClockOperation call;
  call.kind = ClockOperation::Kind::Call;
  call.function = "board_clocks_start";
  call.reason = "test";
  std::string error;
  llvm::Function *f = emitClockStart(
      *m, {modify(0x1000, 0, 1), delay, call, modify(0x1004, 0, 1)}, 32, error);
  ASSERT_NE(f, nullptr) << error;
  const std::string ir = irOf(*f);
  EXPECT_NE(ir.find("store volatile i32 1000"), std::string::npos) << ir;
  EXPECT_NE(ir.find("call void @board_clocks_start()"), std::string::npos)
      << ir;
  llvm::Function *driver = m->getFunction("board_clocks_start");
  ASSERT_NE(driver, nullptr);
  EXPECT_TRUE(driver->isDeclaration());
  // In order: the first write, the delay, the call, the second write.
  const auto first = ir.find("inttoptr (i32 4096");
  const auto counted = ir.find("store volatile i32 1000");
  const auto called = ir.find("call void @board_clocks_start");
  const auto second = ir.find("inttoptr (i32 4100");
  ASSERT_NE(first, std::string::npos) << ir;
  ASSERT_NE(second, std::string::npos) << ir;
  EXPECT_LT(first, counted);
  EXPECT_LT(counted, called);
  EXPECT_LT(called, second);

  auto m2 = module32(ctx);
  delay.cycles = int64_t(1) << 33;
  EXPECT_EQ(emitClockStart(*m2, {delay}, 32, error), nullptr);
  EXPECT_NE(error.find("doesn't fit 32 bits"), std::string::npos) << error;
  auto m3 = moduleAvr(ctx);
  ClockOperation wide;
  wide.kind = ClockOperation::Kind::TimedWrite;
  wide.address = 0x61;
  wide.unlock = 0x180; // a bit past the 8-bit register
  wide.cycles = 4;
  EXPECT_EQ(emitClockStart(*m3, {wide}, 8, error), nullptr);
  EXPECT_NE(error.find("wider than the 8-bit registers"), std::string::npos)
      << error;
}
