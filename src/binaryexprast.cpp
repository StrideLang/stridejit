#include "stride/parser/declarationnode.h"
#include "stride/parser/valuenode.h"
#include "stride/utils/astquery.h"
#include <cmath>
#include <iostream>
#include <numeric>
#include <typeinfo>
#include "stride/utils/logger.h"

#include "stride/stridejit/binaryexprast.hpp"
#include "stride/stridejit/listexprast.hpp"
#include "stride/stridejit/numberexprast.hpp"
#include "stride/stridejit/functionast.hpp"
#include "stride/stridejit/stridecompiler.hpp"
#include "llvm/Support/raw_ostream.h"

using namespace strd;

BinaryExprAST::BinaryExprAST(char Op, std::unique_ptr<ExprAST> LHS,
                             std::unique_ptr<ExprAST> RHS)
    : Op(Op), LHS(std::move(LHS)), RHS(std::move(RHS)) {}

// Integers of unknown data type are signed.
static bool isUnsignedDataType(StrideCompiler &state,
                               const std::string &dataType) {
  auto info = state.getDataTypeInfo(dataType);
  return info.isInteger() && !info.isSigned;
}

// A literal without a suffix takes the data type of the other operand when
// that type holds its value, so UInt8Signal + 1 stays a UInt8 and
// Float32Signal * 0.5 a Float32
static void takeOperandType(StrideCompiler &state, ExprAST &literal,
                            const ExprAST &other) {
  if (!literal.untypedLiteral || !literal.typecast.empty()) {
    return;
  }
  // The other operand's value has the type it is converted to, if any
  const auto &type = other.typecast.empty() ? other.dataType : other.typecast;
  if (!type.empty() && DataTypes::untypedLiteralTakes(*literal.untypedLiteral,
                                                      type, state.m_tree)) {
    literal.dataType = type;
    literal.typecast = type;
  }
}

// Generates the operands. A literal operand is generated after the other
// one, whose data type it can take. Literals generate no instructions, so
// this doesn't change the order of evaluation.
static std::pair<std::pair<llvm::Value *, std::optional<llvm::Type *>>,
                 std::pair<llvm::Value *, std::optional<llvm::Type *>>>
generateOperands(StrideCompiler &state, ExprAST &LHS, ExprAST &RHS) {
  if (LHS.untypedLiteral && !RHS.untypedLiteral) {
    auto right = RHS.codegen(state);
    takeOperandType(state, LHS, RHS);
    auto left = LHS.codegen(state);
    return {left, right};
  }
  auto left = LHS.codegen(state);
  takeOperandType(state, RHS, LHS);
  auto right = RHS.codegen(state);
  return {left, right};
}

static llvm::Function *getOrCreateFunction(StrideCompiler &state) {
  llvm::BasicBlock *curBB = state.Builder->GetInsertBlock();
  if (curBB && curBB->getParent()) {
    return curBB->getParent();
  }
  llvm::FunctionType *fnTy = llvm::FunctionType::get(
      llvm::Type::getVoidTy(*state.TheContext), false);
  llvm::Function *fn = llvm::Function::Create(
      fnTy, llvm::Function::ExternalLinkage, "__anon_expr",
      state.TheModule.get());
  llvm::BasicBlock *bb =
      llvm::BasicBlock::Create(*state.TheContext, "entry", fn);
  state.Builder->SetInsertPoint(bb);
  return fn;
}

// A short name for an operand in the codegen trace: the variable, member or
// literal it is, or what kind of expression it is
static std::string describeOperand(const ExprAST *expr) {
  if (!expr) {
    return "<none>";
  }
  if (auto *var = dynamic_cast<const VariableExprAST *>(expr)) {
    return var->getName();
  }
  if (auto *member = dynamic_cast<const MemberAccessAST *>(expr)) {
    return member->getName().empty()
               ? member->getProperty()
               : member->getName() + "." + member->getProperty();
  }
  if (auto *i = dynamic_cast<const IntExprAST *>(expr)) {
    return std::to_string(i->getValue());
  }
  if (auto *r = dynamic_cast<const RealExprAST *>(expr)) {
    std::ostringstream text;
    text << r->getValue();
    return text.str();
  }
  if (auto *b = dynamic_cast<const BoolExprAST *>(expr)) {
    return b->getValue() ? "on" : "off";
  }
  if (auto *call = dynamic_cast<const CallExprAST *>(expr)) {
    return call->getCallee() + "(...)";
  }
  if (auto *command = dynamic_cast<const LLVMCommandAST *>(expr)) {
    // The instruction, without the output tokens it assigns
    std::string text = command->command;
    size_t llvmAt = text.find("llvm::");
    if (llvmAt != std::string::npos) {
      text = text.substr(llvmAt);
    }
    size_t tokenAt = text.find(" %%");
    if (tokenAt != std::string::npos) {
      text = text.substr(0, tokenAt);
    }
    if (text.size() > 40) {
      text = text.substr(0, 37) + "...";
    }
    return "{" + text + "}";
  }
  if (auto *str = dynamic_cast<const StringExprAST *>(expr)) {
    return "\"" + str->getValue() + "\"";
  }
  if (auto *binary = dynamic_cast<const BinaryExprAST *>(expr)) {
    return std::string("(") + binary->getOp() + ")";
  }
  // Any other node: its class, such as ListExprAST
  std::string name = typeid(*expr).name();
  size_t colon = name.rfind(':');
  if (colon != std::string::npos) {
    name = name.substr(colon + 1);
  } else if (name.rfind("class ", 0) == 0) {
    name = name.substr(6);
  }
  return "<" + name + ">";
}

// Stores the members of a list in an array: `[A, B * 2.0] >> Out`. Returns
// false if they don't fill it exactly.
static bool assignListToArray(StrideCompiler &state, ListExprAST &list,
                              VariableExprAST &destination,
                              llvm::Value *storage, llvm::Type *storageType) {
  if (!storage->getType()->isPointerTy() || !storageType->isArrayTy() ||
      !destination.getIndices().empty()) {
    return false;
  }
  llvm::Type *elementType = storageType->getArrayElementType();
  const uint64_t size = storageType->getArrayNumElements();
  auto element = [&](uint64_t i) {
    auto target = std::make_unique<VariableExprAST>(
        destination.getName(),
        std::vector<std::variant<size_t, std::string>>{size_t(i)});
    target->dataType = destination.dataType;
    return target;
  };

  auto &members = list.elements();
  if (state.isStringType(elementType)) {
    // An assignment of its own copies the characters too
    std::set<std::string> read, written, ports;
    list.collectReferencedVars(read, written, ports);
    if (members.size() != size || read.count(destination.getName())) {
      return false;
    }
    for (uint64_t i = 0; i < size; ++i) {
      BinaryExprAST assignment('=', element(i), std::move(members[i]));
      assignment.codegen(state);
    }
    return true;
  }

  // Every member is read before the first is stored: [A[1], A[0]] >> A
  std::vector<llvm::Value *> values;
  for (auto &member : members) {
    const bool isSigned = !isUnsignedDataType(state, member->dataType);
    auto add = [&](llvm::Value *value) {
      values.push_back(state.convertValue(
          value, elementType, isSigned,
          !isUnsignedDataType(state, destination.dataType)));
    };
    auto *variable = dynamic_cast<VariableExprAST *>(member.get());
    if (variable && variable->getIndices().empty()) {
      auto [whole, wholeType] = variable->codegen(state);
      if (whole && whole->getType()->isPointerTy() && wholeType &&
          (*wholeType)->isArrayTy()) {
        for (uint64_t i = 0; i < (*wholeType)->getArrayNumElements(); ++i) {
          auto *address = state.Builder->CreateConstInBoundsGEP2_64(
              *wholeType, whole, 0, i);
          add(state.Builder->CreateLoad((*wholeType)->getArrayElementType(),
                                        address));
        }
        continue;
      }
    }
    llvm::Value *value = loadConditionValue(*member, state);
    if (!value || !value->getType()->isSingleValueType()) {
      return false;
    }
    add(value);
  }
  if (values.size() != size) {
    return false;
  }
  for (uint64_t i = 0; i < size; ++i) {
    state.createCheckedArrayStore(storageType, storage,
                                  element(i)->getIndices(), values[i],
                                  destination.getName());
  }
  return true;
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
BinaryExprAST::codegen(StrideCompiler &state) {
  if (Logger::isDebugEnabled()) {
    LOG_DEBUG() << "codegen binary " << describeOperand(LHS.get()) << " "
                << Op << " " << describeOperand(RHS.get()) << " at "
                << locationText() << std::endl;
  }

  if (state.debugEmitter && state.debugEmitter->isInitialized() && m_line > 0) {
    state.debugEmitter->emitLocation(*state.Builder, m_line, m_column);
  }

  // Special case '=' because we don't want to emit the LHS as an expression.
  if (Op == '=') {
    // Assignment requires the LHS to be an identifier.
    // This assume we're building without RTTI because LLVM builds that way by
    // default.  If you build LLVM with RTTI this can be changed to a
    // dynamic_cast for automatic error checking.
    VariableExprAST *LHSE = dynamic_cast<VariableExprAST *>(LHS.get());
    std::unique_ptr<VariableExprAST> memberTarget;
    if (!LHSE) {
      // A member that is a variable of its own: RootDomain.status
      if (auto *member = dynamic_cast<MemberAccessAST *>(LHS.get())) {
        memberTarget = std::make_unique<VariableExprAST>(member->portToken());
        LHSE = memberTarget.get();
      }
    }
    if (!LHSE) {
      return {state.LogErrorV("destination of '=' must be a variable"),
              std::nullopt};
    }
    // Codegen the RHS.
    auto [Val, TypePtr] = RHS->codegen(state);
    auto *list = dynamic_cast<ListExprAST *>(RHS.get());
    const bool isVariableList = list && Val && Val->getType()->isTokenTy();
    if (!Val || Val->getType()->isVoidTy() ||
        (!Val->getType()->isSized() && !isVariableList))
      return {Val, std::nullopt};
    // Look up the name.
    llvm::Value *Variable = nullptr;
    std::optional<llvm::Type *> VariableType;
    if (state.NamedValues.find(LHSE->getName()) != state.NamedValues.end()) {

      std::tie(Variable, VariableType) = state.NamedValues[LHSE->getName()];

    } else {
      if (state.NamedValues.find(LHSE->getName()) != state.NamedValues.end()) {
        Variable = state.NamedValues[LHSE->getName()].first;
        assert(state.NamedValues[LHSE->getName()].second.has_value());
        VariableType = state.NamedValues[LHSE->getName()].second;
      } else if (state.globalExists(LHSE->getName())) {
        auto global = state.getGlobal(LHSE->getName());
        Variable = global.first;
        VariableType = global.second;
        assert(VariableType.has_value());
      }
      if (!Variable) {
        return {state.unknownVariable(LHSE->getName(), LHSE->locationText()),
                std::nullopt};
      }
      // Variable = state.Builder->CreateLoad(
      //     VariableType.value(), Variable
      //     //"global_val"          // Optional: debugging name for the
      //     register
      // );
    }
    // The destination isn't generated as an expression, so its index is
    // checked here
    const std::string unknownIndex = state.findUnknownIndex(LHSE->getIndices());
    if (!unknownIndex.empty()) {
      return {state.unknownVariable(unknownIndex, LHSE->locationText()),
              std::nullopt};
    }
    if (isVariableList) {
      if (!VariableType ||
          !assignListToArray(state, *list, *LHSE, Variable, *VariableType)) {
        LOG_ERROR() << locationText() << ": can't write a list of "
                    << list->elements().size() << " to " << LHSE->getName()
                    << std::endl;
        ++state.compileErrors;
      }
      return {Val, std::nullopt};
    }
    if (Logger::isDebugEnabled()) {
      std::string s;
      llvm::raw_string_ostream rso(s);
      Variable->print(rso);
      rso << " = ";
      Val->print(rso);
      LOG_DEBUG() << rso.str() << "\n";
    }
    if (Val->getType()->isPointerTy()) {
      llvm::Type *Type;
      if (!TypePtr.has_value()) {
        return {state.LogErrorV(
                    ("Got pointer without type: " + std::string(Val->getName()))
                        .c_str()),
                std::nullopt};
      }
      Type = TypePtr.value();
      if (auto *varExpr = dynamic_cast<VariableExprAST *>(RHS.get())) {
        auto indeces = varExpr->getIndices();
        if (indeces.size() > 0) {
          // FIXME support ranges
          Val = state.createCheckedArrayLoad(Type, Val, indeces,
                                             varExpr->getName(),
                                             varExpr->getIndexDataType());
        } else {
          Val = state.createVarLoad(Type, Val, varExpr->getName());
        }
      } else {
        Val = state.Builder->CreateLoad(Type, Val);
      }
    }
    // A switch that triggers transitions: remember its value to catch the
    // rising edge once this write has happened.
    std::vector<llvm::Value *> latchPtrs;
    llvm::Value *previousSwitchVal = nullptr;
    auto latchesIt = state.triggerLatches.find(LHSE->getName());
    if (latchesIt != state.triggerLatches.end() &&
        Variable->getType()->isPointerTy() && VariableType.has_value() &&
        VariableType.value()->isIntegerTy(1) && LHSE->getIndices().empty()) {
      for (const auto &latchName : latchesIt->second) {
        auto namedIt = state.NamedValues.find(latchName);
        llvm::Value *latchPtr =
            namedIt != state.NamedValues.end()
                ? namedIt->second.first
                : state.TheModule->getNamedGlobal(latchName);
        if (latchPtr) {
          latchPtrs.push_back(latchPtr);
        }
      }
      if (!latchPtrs.empty()) {
        previousSwitchVal =
            state.Builder->CreateLoad(state.Builder->getInt1Ty(), Variable);
      }
    }

    // Assigning
    const bool hasIndexedLhs =
        Variable->getType()->isPointerTy() && !LHSE->getIndices().empty();
    if (Variable->getType()->isPointerTy() && !VariableType.has_value()) {
      return {state.LogErrorV(
                  ("Got pointer without type: " + std::string(Val->getName()))
                      .c_str()),
              std::nullopt};
    }

    if (Val->getType()->isPointerTy()) {
      if (!TypePtr.has_value()) {
        return {state.LogErrorV(
                    ("Got pointer without type: " + std::string(Val->getName()))
                        .c_str()),
                std::nullopt};
      }
      auto Type = TypePtr.value();
      auto loadInst = state.Builder->CreateLoad(Type, Val);

      if (loadInst->getType()->isDoubleTy() && Type->isIntegerTy()) {
      } else if (hasIndexedLhs) {
        state.createCheckedArrayStore(VariableType.value(), Variable,
                                      LHSE->getIndices(), loadInst,
                                      LHSE->getName(),
                                      LHSE->getIndexDataType());
      } else {
        state.Builder->CreateStore(loadInst, Variable);
      }
    } else {
      if (VariableType.has_value()) {
        // Convert to the data type of the destination, e.g. Int to UInt8
        llvm::Type *storeType = VariableType.value();
        if (storeType->isArrayTy() && !Val->getType()->isArrayTy()) {
          storeType = storeType->getArrayElementType();
        }
        Val = state.convertValue(
            Val, storeType, !isUnsignedDataType(state, RHS->dataType),
            !isUnsignedDataType(state, LHSE->dataType));
      }
      if (hasIndexedLhs) {
        state.createCheckedArrayStore(VariableType.value(), Variable,
                                      LHSE->getIndices(), Val, LHSE->getName(),
                                      LHSE->getIndexDataType());
      } else if (state.NamedValues.find(LHSE->getName()) !=
                 state.NamedValues.end()) {
        if (state.NamedValues[LHSE->getName()]
                .first->getType()
                ->isPointerTy()) {
          state.createVarStore(Val, Variable, LHSE->getName());
        }
      } else {
        // GLobal
        state.createVarStore(Val, Variable, LHSE->getName());
      }
    }
    // A String keeps its characters in its own buffer. A literal or a
    // String of a known size that fits needs no status; one that may not
    // fit is reported like a Concat that may not.
    if (state.isStringType(Val->getType()) ||
        (TypePtr.has_value() && state.isStringType(TypePtr.value()))) {
      StringResultBound copy;
      copy.destination = state.stringCapacity(LHSE->getName());
      if (auto *literal = dynamic_cast<StringExprAST *>(RHS.get())) {
        copy.bound = literal->getValue().size();
      } else if (auto *source = dynamic_cast<VariableExprAST *>(RHS.get())) {
        copy.bound = state.stringCapacity(source->getName());
      }
      if (copy.destination && copy.bound) {
        reportStringResultBound(state, copy, "the value", LHSE->getName(),
                                m_relativeFilename, m_line, m_column);
      }
      state.commitStringWrite(LHSE->getName(), LHSE->getIndices(),
                              /* freshWrite */ true,
                              /* reportStatus */ !copy.cannotTruncate(),
                              LHSE->getIndexDataType());
    }

    if (previousSwitchVal) {
      auto *currentSwitchVal =
          state.Builder->CreateLoad(state.Builder->getInt1Ty(), Variable);
      auto *rose = state.Builder->CreateAnd(
          state.Builder->CreateNot(previousSwitchVal), currentSwitchVal);
      for (auto *latchPtr : latchPtrs) {
        auto *latched =
            state.Builder->CreateLoad(state.Builder->getInt1Ty(), latchPtr);
        state.Builder->CreateStore(state.Builder->CreateOr(latched, rose),
                                   latchPtr);
      }
    }

    if (typecast.size() > 0) {
      Val = state.convertToDataType(Val, LHSE->dataType, typecast);
    }
    if (state.NamedValues.find(LHSE->getName()) != state.NamedValues.end()) {
      if (!state.NamedValues[LHSE->getName()].first->getType()->isPointerTy()) {
        state.NamedValues[LHSE->getName()] = {Val, Val->getType()};
      }
    }
    if (Logger::isDebugEnabled()) {
      std::string s;
      llvm::raw_string_ostream rso(s);
      Val->print(rso);
      LOG_DEBUG() << rso.str() << "\n";
    }
    return {Val, std::nullopt};
  } else {

    auto operands = generateOperands(state, *LHS, *RHS);
    auto [L, LType] = operands.first;
    auto [R, RType] = operands.second;
    if (!L || !R)
      return {nullptr, std::nullopt};
    if (Logger::isDebugEnabled()) {
      std::string s;
      llvm::raw_string_ostream rso(s);
      L->print(rso);
      rso << " " << Op << " ";
      R->print(rso);
      LOG_DEBUG() << rso.str() << "\n";
    }
    if (L->getType()->isPointerTy()) {
      if (!LType.has_value()) {
        return {nullptr, std::nullopt};
      }
      if (auto *varExpr = dynamic_cast<VariableExprAST *>(LHS.get())) {
        auto indeces = varExpr->getIndices();
        if (indeces.size() > 0) {
          // FIXME support ranges
          llvm::Type *gepElemType = LType.value();
          if (gepElemType->isArrayTy()) {
            gepElemType =
                static_cast<llvm::ArrayType *>(gepElemType)->getElementType();
          }
          L = state.createCheckedArrayLoad(LType.value(), L, indeces,
                                           varExpr->getName(),
                                           varExpr->getIndexDataType());
          LType = gepElemType;
        } else {
          L = state.createVarLoad(LType.value(), L, varExpr->getName());
        }
      } else {
        L = state.Builder->CreateLoad(LType.value(), L);
      }
    }

    if (R->getType()->isPointerTy()) {
      if (!RType.has_value()) {
        return {nullptr, std::nullopt};
      }
      if (auto *varExpr = dynamic_cast<VariableExprAST *>(RHS.get())) {
        auto indeces = varExpr->getIndices();
        if (indeces.size() > 0) {
          // FIXME support ranges
          llvm::Type *gepElemType = RType.value();
          if (gepElemType->isArrayTy()) {
            gepElemType =
                static_cast<llvm::ArrayType *>(gepElemType)->getElementType();
          }
          R = state.createCheckedArrayLoad(RType.value(), R, indeces,
                                           varExpr->getName(),
                                           varExpr->getIndexDataType());
          RType = gepElemType;
        } else {
          R = state.createVarLoad(RType.value(), R, varExpr->getName());
        }
      } else {
        R = state.Builder->CreateLoad(RType.value(), R);
      }
    }
    if (!LType.has_value()) {
      LType = L->getType();
    }
    if (!RType.has_value()) {
      RType = R->getType();
    }

    // Mixed operands are converted to their promoted type (see
    // DataTypes::promote): integers to floats, and signed with unsigned to a
    // signed type that holds both. The promoted type's sign decides signed
    // or unsigned division and comparison.
    bool lUnsigned = isUnsignedDataType(state, LHS->dataType);
    bool rUnsigned = isUnsignedDataType(state, RHS->dataType);
    bool opUnsigned = false;
    std::string promoted;
    if (!LHS->dataType.empty() && !RHS->dataType.empty()) {
      promoted = DataTypes::promote(LHS->dataType, RHS->dataType, state.m_tree);
      // Operands the resolver converts (e.g. to the wider type of the
      // stream's destination) take part with the type they are converted to
      for (const auto *operand : {LHS.get(), RHS.get()}) {
        if (!promoted.empty() && !operand->typecast.empty()) {
          promoted =
              DataTypes::promote(promoted, operand->typecast, state.m_tree);
        }
      }
    }
    auto promotedInfo = state.getDataTypeInfo(promoted);
    bool numericOperands =
        ((*LType)->isIntegerTy() || (*LType)->isFloatingPointTy()) &&
        ((*RType)->isIntegerTy() || (*RType)->isFloatingPointTy());
    if (promotedInfo.isNumeric() && numericOperands) {
      auto *promotedType = state.getLLVMTypeForDataType(promotedInfo);
      L = state.convertValue(L, promotedType, !lUnsigned,
                             promotedInfo.isSigned);
      R = state.convertValue(R, promotedType, !rUnsigned,
                             promotedInfo.isSigned);
      LType = promotedType;
      RType = promotedType;
      opUnsigned = promotedInfo.isInteger() && !promotedInfo.isSigned;
      dataType = promoted;
    } else if ((*LType)->isFloatingPointTy() && (*RType)->isIntegerTy()) {
      R = state.convertValue(R, *LType, !rUnsigned);
      RType = LType;
    } else if ((*LType)->isIntegerTy() && (*RType)->isFloatingPointTy()) {
      L = state.convertValue(L, *RType, !lUnsigned);
      LType = RType;
    } else if ((*LType)->isFloatingPointTy() &&
               (*RType)->isFloatingPointTy()) {
      if ((*LType)->getPrimitiveSizeInBits() <
          (*RType)->getPrimitiveSizeInBits()) {
        L = state.convertValue(L, *RType);
        LType = RType;
      } else if ((*RType)->getPrimitiveSizeInBits() <
                 (*LType)->getPrimitiveSizeInBits()) {
        R = state.convertValue(R, *LType);
        RType = LType;
      }
    } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
      unsigned lBits = (*LType)->getIntegerBitWidth();
      unsigned rBits = (*RType)->getIntegerBitWidth();
      if (lBits < rBits) {
        L = state.convertValue(L, *RType, !lUnsigned);
        LType = RType;
        opUnsigned = lUnsigned && rUnsigned;
      } else if (rBits < lBits) {
        R = state.convertValue(R, *LType, !rUnsigned);
        RType = LType;
        opUnsigned = lUnsigned && rUnsigned;
      } else {
        // Without data types the operands are treated as signed unless both
        // are unsigned
        opUnsigned = lUnsigned && rUnsigned;
      }
    }

    llvm::Value *Val{nullptr};
    std::optional<llvm::Type *> Type;
    switch (Op) {
    case '+': {
      if (*LType == state.typesMap[DataTypes::String] &&
          *RType == state.typesMap[DataTypes::String]) {
        llvm::Function *TheFunction = getOrCreateFunction(state);
        llvm::Type *stringTy = state.typesMap[DataTypes::String];
        llvm::ArrayType *arrayTy = llvm::ArrayType::get(stringTy, 2);
        llvm::AllocaInst *arrayAlloc =
            state.CreateEntryBlockAlloca(TheFunction, "concat_arr", arrayTy);
        llvm::AllocaInst *allocOut =
            state.CreateEntryBlockAlloca(TheFunction, "concat_out", stringTy);

        llvm::Value *zero = llvm::ConstantInt::get(
            llvm::Type::getInt32Ty(*state.TheContext), 0);
        llvm::Value *one = llvm::ConstantInt::get(
            llvm::Type::getInt32Ty(*state.TheContext), 1);
        llvm::Value *elem0 = state.Builder->CreateInBoundsGEP(
            arrayTy, arrayAlloc, {zero, zero}, "elem0");
        llvm::Value *elem1 = state.Builder->CreateInBoundsGEP(
            arrayTy, arrayAlloc, {zero, one}, "elem1");
        state.Builder->CreateStore(L, elem0);
        state.Builder->CreateStore(R, elem1);

        llvm::Type *ptrTy = llvm::PointerType::get(*state.TheContext, 0);
        llvm::Type *i32Ty = llvm::Type::getInt32Ty(*state.TheContext);
        llvm::Function *concatFunc =
            state.getFunctionInModule("__stride_rt_string_concat_n");
        if (!concatFunc) {
          llvm::FunctionType *fnTy = llvm::FunctionType::get(
              llvm::Type::getInt8Ty(*state.TheContext),
              {ptrTy, i32Ty, ptrTy, i32Ty, ptrTy}, false);
          concatFunc = llvm::Function::Create(
              fnTy, llvm::Function::ExternalLinkage,
              "__stride_rt_string_concat_n", state.TheModule.get());
        }
        // Scratch for the result's characters (see takeScratch)
        std::vector<std::unique_ptr<ExprAST>> noArgs;
        std::vector<std::unique_ptr<ExprAST>> operands;
        operands.push_back(std::move(LHS));
        operands.push_back(std::move(RHS));
        StringResultBound result =
            stringResultBound(state, "sum", operands, noArgs, noArgs);
        LHS = std::move(operands[0]);
        RHS = std::move(operands[1]);
        reportStringResultBound(state, result, "+", "the destination",
                                m_relativeFilename, m_line, m_column);
        uint64_t bytes = result.bytes;
        llvm::Value *concatStatus = state.Builder->CreateCall(
            concatFunc,
            {arrayAlloc, state.Builder->getInt32(2), state.takeScratch(bytes),
             state.Builder->getInt32(static_cast<uint32_t>(bytes)), allocOut},
            "concat_status");
        if (!result.cannotTruncate()) {
          state.recordStatus(concatStatus);
        }
        Val = state.Builder->CreateLoad(stringTy, allocOut, "concat_res");
        Type = stringTy;
        break;
      }
      if ((*LType)->isFloatingPointTy() && (*RType)->isFloatingPointTy()) {
        Val = state.Builder->CreateFAdd(L, R, "addtmp");
        Type = *LType;
      } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
        Val = state.Builder->CreateAdd(L, R, "addtmp");
        Type = *LType;
      }
      break;
    }
    case '-': {
      if ((*LType)->isFloatingPointTy() && (*RType)->isFloatingPointTy()) {
        Val = state.Builder->CreateFSub(L, R, "subtmp");
        Type = *LType;
      } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
        Val = state.Builder->CreateSub(L, R, "subtmp");
        Type = *LType;
      }
      break;
    }
    case '*': {
      if ((*LType)->isFloatingPointTy() && (*RType)->isFloatingPointTy()) {
        Val = state.Builder->CreateFMul(L, R, "multmp");
        Type = *LType;
      } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
        Val = state.Builder->CreateMul(L, R, "multmp");
        Type = *LType;
      }
      break;
    }
    case '/': {
      if ((*LType)->isFloatingPointTy() && (*RType)->isFloatingPointTy()) {
        Val = state.Builder->CreateFDiv(L, R, "divtmp");
        Type = *LType;
      } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
        Val = opUnsigned ? state.Builder->CreateUDiv(L, R, "divtmp")
                         : state.Builder->CreateSDiv(L, R, "divtmp");
        Type = *LType;
      }
      break;
    }
    case ':': { // equal
      if (*LType == state.typesMap[DataTypes::String] &&
          *RType == state.typesMap[DataTypes::String]) {
        llvm::Function *TheFunction = getOrCreateFunction(state);
        llvm::Type *stringTy = state.typesMap[DataTypes::String];
        llvm::AllocaInst *allocA =
            state.CreateEntryBlockAlloca(TheFunction, "streq_a", stringTy);
        llvm::AllocaInst *allocB =
            state.CreateEntryBlockAlloca(TheFunction, "streq_b", stringTy);
        state.Builder->CreateStore(L, allocA);
        state.Builder->CreateStore(R, allocB);

        llvm::Type *ptrTy = llvm::PointerType::get(*state.TheContext, 0);
        llvm::Function *eqFunc =
            state.getFunctionInModule("__stride_rt_string_equal");
        if (!eqFunc) {
          llvm::FunctionType *fnTy = llvm::FunctionType::get(
              llvm::Type::getInt1Ty(*state.TheContext),
              {ptrTy, ptrTy}, false);
          eqFunc = llvm::Function::Create(
              fnTy, llvm::Function::ExternalLinkage,
              "__stride_rt_string_equal", state.TheModule.get());
        }
        L = state.Builder->CreateCall(eqFunc, {allocA, allocB}, "streq");
        Val = state.Builder->CreateUIToFP(
            L, state.realType(), "booltmp");
        Type = llvm::Type::getInt1Ty(*state.TheContext);
        break;
      }
      if ((*LType)->isFloatingPointTy() && (*RType)->isFloatingPointTy()) {
        L = state.Builder->CreateFCmpUEQ(L, R, "cmptmp");
      } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
        L = state.Builder->CreateICmpEQ(L, R, "cmptmp");
      }
      // Convert bool 0/1 to double 0.0 or 1.0
      Val = state.Builder->CreateUIToFP(
          L, state.realType(), "booltmp");
      Type = llvm::Type::getInt1Ty(*state.TheContext);

      break;
    }
    case '!': { // not equal
      if (*LType == state.typesMap[DataTypes::String] &&
          *RType == state.typesMap[DataTypes::String]) {
        llvm::Function *TheFunction = getOrCreateFunction(state);
        llvm::Type *stringTy = state.typesMap[DataTypes::String];
        llvm::AllocaInst *allocA =
            state.CreateEntryBlockAlloca(TheFunction, "strne_a", stringTy);
        llvm::AllocaInst *allocB =
            state.CreateEntryBlockAlloca(TheFunction, "strne_b", stringTy);
        state.Builder->CreateStore(L, allocA);
        state.Builder->CreateStore(R, allocB);

        llvm::Type *ptrTy = llvm::PointerType::get(*state.TheContext, 0);
        llvm::Function *eqFunc =
            state.getFunctionInModule("__stride_rt_string_equal");
        if (!eqFunc) {
          llvm::FunctionType *fnTy = llvm::FunctionType::get(
              llvm::Type::getInt1Ty(*state.TheContext),
              {ptrTy, ptrTy}, false);
          eqFunc = llvm::Function::Create(
              fnTy, llvm::Function::ExternalLinkage,
              "__stride_rt_string_equal", state.TheModule.get());
        }
        llvm::Value *eqVal =
            state.Builder->CreateCall(eqFunc, {allocA, allocB}, "streq");
        L = state.Builder->CreateNot(eqVal, "strne");
        Val = state.Builder->CreateUIToFP(
            L, state.realType(), "booltmp");
        Type = llvm::Type::getInt1Ty(*state.TheContext);
        break;
      }
      if ((*LType)->isFloatingPointTy() && (*RType)->isFloatingPointTy()) {
        L = state.Builder->CreateFCmpUNE(L, R, "cmptmp");
      } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
        L = state.Builder->CreateICmpNE(L, R, "cmptmp");
      }
      // Convert bool 0/1 to double 0.0 or 1.0
      Val = state.Builder->CreateUIToFP(
          L, state.realType(), "booltmp");
      Type = llvm::Type::getInt1Ty(*state.TheContext);

      break;
    }
    case '<': {
      if (*LType == state.typesMap[DataTypes::String] &&
          *RType == state.typesMap[DataTypes::String]) {
        llvm::Function *TheFunction = getOrCreateFunction(state);
        llvm::Type *stringTy = state.typesMap[DataTypes::String];
        llvm::AllocaInst *allocA =
            state.CreateEntryBlockAlloca(TheFunction, "strlt_a", stringTy);
        llvm::AllocaInst *allocB =
            state.CreateEntryBlockAlloca(TheFunction, "strlt_b", stringTy);
        state.Builder->CreateStore(L, allocA);
        state.Builder->CreateStore(R, allocB);

        llvm::Type *ptrTy = llvm::PointerType::get(*state.TheContext, 0);
        llvm::Function *cmpFunc =
            state.getFunctionInModule("__stride_rt_string_compare");
        if (!cmpFunc) {
          llvm::FunctionType *fnTy = llvm::FunctionType::get(
              llvm::Type::getInt32Ty(*state.TheContext),
              {ptrTy, ptrTy}, false);
          cmpFunc = llvm::Function::Create(
              fnTy, llvm::Function::ExternalLinkage,
              "__stride_rt_string_compare", state.TheModule.get());
        }
        llvm::Value *cmpVal =
            state.Builder->CreateCall(cmpFunc, {allocA, allocB}, "strcmp");
        L = state.Builder->CreateICmpSLT(
            cmpVal, llvm::ConstantInt::get(llvm::Type::getInt32Ty(*state.TheContext), 0),
            "cmptmp");
        Val = state.Builder->CreateUIToFP(
            L, state.realType(), "booltmp");
        Type = llvm::Type::getInt1Ty(*state.TheContext);
        break;
      }
      if ((*LType)->isFloatingPointTy() && (*RType)->isFloatingPointTy()) {
        L = state.Builder->CreateFCmpULT(L, R, "cmptmp");
      } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
        L = opUnsigned ? state.Builder->CreateICmpULT(L, R, "cmptmp")
                       : state.Builder->CreateICmpSLT(L, R, "cmptmp");
      }
      // Convert bool 0/1 to double 0.0 or 1.0
      Val = state.Builder->CreateUIToFP(
          L, state.realType(), "booltmp");
      Type = llvm::Type::getInt1Ty(*state.TheContext);

      break;
    }
    case '>': {
      if (*LType == state.typesMap[DataTypes::String] &&
          *RType == state.typesMap[DataTypes::String]) {
        llvm::Function *TheFunction = getOrCreateFunction(state);
        llvm::Type *stringTy = state.typesMap[DataTypes::String];
        llvm::AllocaInst *allocA =
            state.CreateEntryBlockAlloca(TheFunction, "strgt_a", stringTy);
        llvm::AllocaInst *allocB =
            state.CreateEntryBlockAlloca(TheFunction, "strgt_b", stringTy);
        state.Builder->CreateStore(L, allocA);
        state.Builder->CreateStore(R, allocB);

        llvm::Type *ptrTy = llvm::PointerType::get(*state.TheContext, 0);
        llvm::Function *cmpFunc =
            state.getFunctionInModule("__stride_rt_string_compare");
        if (!cmpFunc) {
          llvm::FunctionType *fnTy = llvm::FunctionType::get(
              llvm::Type::getInt32Ty(*state.TheContext),
              {ptrTy, ptrTy}, false);
          cmpFunc = llvm::Function::Create(
              fnTy, llvm::Function::ExternalLinkage,
              "__stride_rt_string_compare", state.TheModule.get());
        }
        llvm::Value *cmpVal =
            state.Builder->CreateCall(cmpFunc, {allocA, allocB}, "strcmp");
        L = state.Builder->CreateICmpSGT(
            cmpVal, llvm::ConstantInt::get(llvm::Type::getInt32Ty(*state.TheContext), 0),
            "cmptmp");
        Val = state.Builder->CreateUIToFP(
            L, state.realType(), "booltmp");
        Type = llvm::Type::getInt1Ty(*state.TheContext);
        break;
      }
      if ((*LType)->isFloatingPointTy() && (*RType)->isFloatingPointTy()) {
        L = state.Builder->CreateFCmpUGT(L, R, "cmptmp");
      } else if ((*LType)->isIntegerTy() && (*RType)->isIntegerTy()) {
        L = opUnsigned ? state.Builder->CreateICmpUGT(L, R, "cmptmp")
                       : state.Builder->CreateICmpSGT(L, R, "cmptmp");
      }
      // Convert bool 0/1 to double 0.0 or 1.0
      Val = state.Builder->CreateUIToFP(
          L, state.realType(), "booltmp");
      Type = llvm::Type::getInt1Ty(*state.TheContext);

      break;
    }
    default:
      break;
    }
    if (Val) {
      if (typecast.size() > 0) {
        auto *original = Val;
        Val = state.convertToDataType(Val, dataType, typecast);
        if (Val != original) {
          Type = Val->getType();
        }
      }
      return {Val, Type};
    }
  }

  return {state.LogErrorV("invalid binary operator"), std::nullopt};
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
BoolExprAST::codegen(StrideCompiler &state) {
  return {
      llvm::ConstantInt::get(*state.TheContext, llvm::APInt(1, Val ? 1 : 0)),
      llvm::Type::getInt1Ty(*state.TheContext)};
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
MemberAccessAST::codegen(StrideCompiler &state) {
  // `Buf.frame` is a zero-copy peek at the current frame
  auto bufferIt = state.bufferSpecs.find(Name);
  if (bufferIt != state.bufferSpecs.end() && Property == "frame" &&
      state.NamedValues.find(Name) == state.NamedValues.end()) {
    return BufferViewExprAST(bufferIt->second).codegen(state);
  }
  // TODO mangle port property names to avoid clashes
  std::string portToken = Name.empty() ? Property : (Name + "_" + Property);
  if (state.NamedValues.find(portToken) == state.NamedValues.end()) {
    if (!Name.empty() && state.NamedValues.find(Property) != state.NamedValues.end()) {
      portToken = Property;
    } else if (state.globalExists(portToken)) {
      auto global = state.getGlobal(portToken);
      state.NamedValues[portToken] = global;
    } else {
      bool found = false;
      for (const auto &kv : state.NamedValues) {
        if (kv.first.size() > Property.size() + 1 &&
            kv.first.rfind("_" + Property) == kv.first.size() - Property.size() - 1) {
          portToken = kv.first;
          found = true;
          break;
        }
      }
      if (!found) {
        return {
            state.LogErrorV(("Unknown port property name: " + portToken).c_str()),
            std::nullopt};
      }
    }
  }
  auto [V, VType] = state.NamedValues[portToken];
  if (V && V->getType()->isPointerTy()) {
    llvm::Type *elemTy = VType.has_value() ? VType.value()
                                           : llvm::Type::getInt32Ty(*state.TheContext);
    V = state.Builder->CreateLoad(elemTy, V, portToken);
  }
  if (typecast.size() > 0) {
    auto *original = V;
    V = state.convertToDataType(V, dataType, typecast);
    if (V != original) {
      VType = V->getType();
    }
  }
  return {V, VType};
}

ResetExprAST::ResetExprAST(std::string Name, std::unique_ptr<ExprAST> Condition,
                           std::vector<std::unique_ptr<ExprAST>> Expressions)
    : Name(Name), Condition(std::move(Condition)),
      Expressions(std::move(Expressions)) {}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
ResetExprAST::codegen(StrideCompiler &state) {
  llvm::Function *TheFunction = state.Builder->GetInsertBlock()->getParent();
  llvm::Value *V = loadConditionValue(*Condition, state);
  if (!V)
    return {nullptr, std::nullopt};
  if (V->getType()->isFloatingPointTy()) {
    V = state.Builder->CreateFCmpONE(
        V, llvm::ConstantFP::get(V->getType(), 0.0), "ifcond");
  } else if (V->getType()->isIntegerTy() &&
             !V->getType()->isIntegerTy(1)) {
    V = state.Builder->CreateICmpNE(
        V, llvm::ConstantInt::get(V->getType(), 0), "ifcond");
  }
  llvm::BasicBlock *ThenBB =
      llvm::BasicBlock::Create(*state.TheContext, "then", TheFunction);
  llvm::BasicBlock *MergeBB =
      llvm::BasicBlock::Create(*state.TheContext, "ifcont", TheFunction);

  llvm::BasicBlock *SkippedBB = state.Builder->GetInsertBlock();
  state.Builder->CreateCondBr(V, ThenBB, MergeBB);
  state.Builder->SetInsertPoint(ThenBB);

  const auto valuesBefore = state.NamedValues;
  for (auto &expr : Expressions) {
    expr->codegen(state);
  }

  llvm::BasicBlock *ThenEndBB = state.Builder->GetInsertBlock();
  state.Builder->CreateBr(MergeBB);
  state.Builder->SetInsertPoint(MergeBB);

  // A loop's signals are values, not storage: one written here has its new
  // value only when the condition was on, and keeps the one it had otherwise
  for (const auto &[name, before] : valuesBefore) {
    auto after = state.NamedValues.find(name);
    if (after == state.NamedValues.end() || !before.first ||
        !after->second.first || after->second.first == before.first ||
        before.first->getType()->isPointerTy() ||
        after->second.first->getType() != before.first->getType()) {
      continue;
    }
    llvm::PHINode *merged =
        state.Builder->CreatePHI(before.first->getType(), 2, name);
    merged->addIncoming(before.first, SkippedBB);
    merged->addIncoming(after->second.first, ThenEndBB);
    after->second.first = merged;
  }

  return {nullptr, std::nullopt};
}

bool BinaryExprAST::writesTo(const std::string &varName) const {
  if (Op == '=') {
    if (auto *varExpr = dynamic_cast<VariableExprAST *>(LHS.get())) {
      return varExpr->getName() == varName;
    }
  }
  return false;
}

bool ResetExprAST::writesTo(const std::string &varName) const {
  for (const auto &expr : Expressions) {
    if (expr->writesTo(varName))
      return true;
  }
  return false;
}

RateScheduleSpec RateScheduleSpec::build(double domainRate, double chainRate,
                                         const std::string &phaseFieldName,
                                         const std::string &boundarySignal) {
  RateScheduleSpec spec;
  spec.domainRate = domainRate;
  spec.chainRate = chainRate;
  spec.phaseStateFieldName = phaseFieldName;
  spec.transitionSignalName = boundarySignal;

  if (domainRate <= 0.0 || chainRate <= 0.0 ||
      std::abs(domainRate - chainRate) < 1e-9) {
    spec.isExactInteger = true;
    spec.intFactor = 1;
    return spec;
  }

  double ratio =
      (chainRate > domainRate) ? (chainRate / domainRate) : (domainRate / chainRate);
  int64_t roundedRatio = static_cast<int64_t>(std::llround(ratio));
  if (roundedRatio >= 1 && std::abs(ratio - static_cast<double>(roundedRatio)) < 1e-9) {
    spec.isExactInteger = true;
    spec.intFactor = roundedRatio;
    spec.useInt64Phase = true;
    spec.stepD = (chainRate < domainRate) ? roundedRatio : 1;
    spec.stepC = (chainRate > domainRate) ? roundedRatio : 1;
    return spec;
  }

  spec.isExactInteger = false;
  // Check if both rates can be scaled to exact integers (up to 1e6 scale for decimal rates)
  constexpr double kMaxIntRate = 1e12;
  bool canUseInt64 = false;
  int64_t scaledD = 0;
  int64_t scaledC = 0;
  for (double scale : {1.0, 1000.0, 1000000.0}) {
    double dScaled = domainRate * scale;
    double cScaled = chainRate * scale;
    if (dScaled < kMaxIntRate && cScaled < kMaxIntRate) {
      int64_t dInt = static_cast<int64_t>(std::llround(dScaled));
      int64_t cInt = static_cast<int64_t>(std::llround(cScaled));
      if (dInt > 0 && cInt > 0 &&
          std::abs(dScaled - static_cast<double>(dInt)) < 1e-6 &&
          std::abs(cScaled - static_cast<double>(cInt)) < 1e-6) {
        int64_t g = std::gcd(dInt, cInt);
        scaledD = dInt / g;
        scaledC = cInt / g;
        canUseInt64 = true;
        break;
      }
    }
  }

  if (canUseInt64) {
    spec.useInt64Phase = true;
    spec.stepD = scaledD;
    spec.stepC = scaledC;
  } else {
    spec.useInt64Phase = false;
  }

  return spec;
}

DownsampleExprAST::DownsampleExprAST(
    RateScheduleSpec schedule,
    std::vector<std::unique_ptr<ExprAST>> expressions, DownsampleMode mode)
    : Schedule(std::move(schedule)), Mode(mode),
      Expressions(std::move(expressions)) {}

void DownsampleExprAST::emitPreDecimateTick(StrideCompiler & /*state*/) {
  // Extension hook for DownsampleMode::SlidingAverage / LowPassFilter:
  // accumulate or filter input samples on every domain tick before decimation.
}

void DownsampleExprAST::emitActiveTickBody(StrideCompiler &state) {
  for (auto &expr : Expressions) {
    expr->codegen(state);
  }
}

void DownsampleExprAST::emitTickAdvance(StrideCompiler &state,
                                        llvm::Value *phasePtr,
                                        llvm::Value *currentPhase,
                                        llvm::BasicBlock *execEndBB,
                                        llvm::BasicBlock *entryBB,
                                        llvm::BasicBlock *mergeBB) {
  state.Builder->SetInsertPoint(mergeBB);
  if (Schedule.isExactInteger) {
    // Integer counter (i32): next = (counter + 1 >= N) ? 0 : (counter + 1)
    llvm::Type *i32Ty = llvm::Type::getInt32Ty(*state.TheContext);
    llvm::Value *one = llvm::ConstantInt::get(i32Ty, 1);
    llvm::Value *limit =
        llvm::ConstantInt::get(i32Ty, static_cast<int32_t>(Schedule.intFactor));
    llvm::Value *inc = state.Builder->CreateAdd(currentPhase, one, "ds.inc");
    llvm::Value *wrapCond =
        state.Builder->CreateICmpSGE(inc, limit, "ds.wrap.cond");
    llvm::Value *zero = llvm::ConstantInt::get(i32Ty, 0);
    llvm::Value *nextCount =
        state.Builder->CreateSelect(wrapCond, zero, inc, "ds.next");
    state.Builder->CreateStore(nextCount, phasePtr);
  } else if (Schedule.useInt64Phase) {
    // Exact integer Bresenham phase accumulator (i64):
    // In active branch: phaseAfterExec = currentPhase + stepD
    // In merge block:   nextPhase = phi(phaseAfterExec, currentPhase) - stepC
    llvm::Type *i64Ty = llvm::Type::getInt64Ty(*state.TheContext);
    state.Builder->SetInsertPoint(execEndBB);
    llvm::Value *stepDVal = llvm::ConstantInt::get(i64Ty, Schedule.stepD);
    llvm::Value *phaseAfterExec =
        state.Builder->CreateAdd(currentPhase, stepDVal, "ds.phase.exec");
    state.Builder->CreateBr(mergeBB);

    state.Builder->SetInsertPoint(mergeBB);
    llvm::PHINode *phasePhi =
        state.Builder->CreatePHI(i64Ty, 2, "ds.phase.merged");
    phasePhi->addIncoming(phaseAfterExec, execEndBB);
    phasePhi->addIncoming(currentPhase, entryBB);
    llvm::Value *stepCVal = llvm::ConstantInt::get(i64Ty, Schedule.stepC);
    llvm::Value *nextPhase =
        state.Builder->CreateSub(phasePhi, stepCVal, "ds.phase.next");
    state.Builder->CreateStore(nextPhase, phasePtr);
  } else {
    // Floating-point phase accumulator (double):
    llvm::Type *dblTy = state.realType();
    state.Builder->SetInsertPoint(execEndBB);
    llvm::Value *stepDVal = llvm::ConstantFP::get(dblTy, Schedule.domainRate);
    llvm::Value *phaseAfterExec =
        state.Builder->CreateFAdd(currentPhase, stepDVal, "ds.phase.exec");
    state.Builder->CreateBr(mergeBB);

    state.Builder->SetInsertPoint(mergeBB);
    llvm::PHINode *phasePhi =
        state.Builder->CreatePHI(dblTy, 2, "ds.phase.merged");
    phasePhi->addIncoming(phaseAfterExec, execEndBB);
    phasePhi->addIncoming(currentPhase, entryBB);
    llvm::Value *stepCVal = llvm::ConstantFP::get(dblTy, Schedule.chainRate);
    llvm::Value *nextPhase =
        state.Builder->CreateFSub(phasePhi, stepCVal, "ds.phase.next");
    state.Builder->CreateStore(nextPhase, phasePtr);
  }
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
DownsampleExprAST::codegen(StrideCompiler &state) {
  if (Expressions.empty()) {
    return {nullptr, std::nullopt};
  }

  auto it = state.NamedValues.find(Schedule.phaseStateFieldName);
  if ((it == state.NamedValues.end() || !it->second.first) &&
      state.globalExists(Schedule.phaseStateFieldName)) {
    state.NamedValues[Schedule.phaseStateFieldName] =
        state.getGlobal(Schedule.phaseStateFieldName);
    it = state.NamedValues.find(Schedule.phaseStateFieldName);
  }
  if (it == state.NamedValues.end() || !it->second.first) {
    // Fallback if state field is unavailable: execute directly
    for (auto &expr : Expressions) {
      expr->codegen(state);
    }
    return {nullptr, std::nullopt};
  }

  emitPreDecimateTick(state);

  llvm::Value *phasePtr = it->second.first;
  llvm::Type *phaseTy =
      Schedule.isExactInteger
          ? llvm::Type::getInt32Ty(*state.TheContext)
          : (Schedule.useInt64Phase
                 ? llvm::Type::getInt64Ty(*state.TheContext)
                 : state.realType());

  llvm::BasicBlock *entryBB = state.Builder->GetInsertBlock();
  llvm::Function *TheFunction = entryBB->getParent();

  llvm::Value *currentPhase =
      state.Builder->CreateLoad(phaseTy, phasePtr, "ds.phase");
  llvm::Value *shouldRun = nullptr;
  if (Schedule.isExactInteger) {
    shouldRun = state.Builder->CreateICmpEQ(
        currentPhase, llvm::ConstantInt::get(phaseTy, 0), "ds.cond");
  } else if (Schedule.useInt64Phase) {
    shouldRun = state.Builder->CreateICmpSLE(
        currentPhase, llvm::ConstantInt::get(phaseTy, 0), "ds.cond");
  } else {
    shouldRun = state.Builder->CreateFCmpOLE(
        currentPhase, llvm::ConstantFP::get(phaseTy, 1e-9), "ds.cond");
  }

  llvm::BasicBlock *thenBB =
      llvm::BasicBlock::Create(*state.TheContext, "downsample.exec", TheFunction);
  llvm::BasicBlock *mergeBB =
      llvm::BasicBlock::Create(*state.TheContext, "downsample.cont", TheFunction);

  state.Builder->CreateCondBr(shouldRun, thenBB, mergeBB);
  state.Builder->SetInsertPoint(thenBB);

  emitActiveTickBody(state);

  llvm::BasicBlock *execEndBB = state.Builder->GetInsertBlock();
  if (Schedule.isExactInteger) {
    state.Builder->CreateBr(mergeBB);
  }

  emitTickAdvance(state, phasePtr, currentPhase, execEndBB, entryBB, mergeBB);

  return {nullptr, std::nullopt};
}

bool DownsampleExprAST::writesTo(const std::string &varName) const {
  for (const auto &expr : Expressions) {
    if (expr->writesTo(varName))
      return true;
  }
  return false;
}

UpsampleExprAST::UpsampleExprAST(
    RateScheduleSpec schedule,
    std::vector<std::unique_ptr<ExprAST>> expressions, UpsampleMode mode)
    : Schedule(std::move(schedule)), Mode(mode),
      Expressions(std::move(expressions)) {}

void UpsampleExprAST::emitPreLoopCapture(StrideCompiler & /*state*/) {
  // Extension hook for UpsampleMode::LinearInterpolate / WindowedSinc:
  // capture previous and current upstream boundary sample before sub-tick loop.
}

void UpsampleExprAST::emitSubTickBody(StrideCompiler &state,
                                      llvm::Value * /*subTickIndex*/,
                                      llvm::Value * /*subTickCount*/) {
  for (auto &expr : Expressions) {
    expr->codegen(state);
  }
}

void UpsampleExprAST::emitPostLoopUpdate(StrideCompiler & /*state*/) {
  // Extension hook for UpsampleMode::LinearInterpolate / WindowedSinc:
  // update history state after the sub-tick loop finishes.
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
UpsampleExprAST::codegen(StrideCompiler &state) {
  if (Expressions.empty()) {
    return {nullptr, std::nullopt};
  }

  emitPreLoopCapture(state);

  llvm::BasicBlock *preheaderBB = state.Builder->GetInsertBlock();
  llvm::Function *TheFunction = preheaderBB->getParent();

  llvm::BasicBlock *headerBB =
      llvm::BasicBlock::Create(*state.TheContext, "upsample.cond", TheFunction);
  llvm::BasicBlock *bodyBB =
      llvm::BasicBlock::Create(*state.TheContext, "upsample.body", TheFunction);
  llvm::BasicBlock *afterBB =
      llvm::BasicBlock::Create(*state.TheContext, "upsample.end", TheFunction);

  if (Schedule.isExactInteger) {
    llvm::Type *i32Ty = llvm::Type::getInt32Ty(*state.TheContext);
    llvm::Value *zero = llvm::ConstantInt::get(i32Ty, 0);
    llvm::Value *one = llvm::ConstantInt::get(i32Ty, 1);
    llvm::Value *countVal =
        llvm::ConstantInt::get(i32Ty, static_cast<int32_t>(Schedule.intFactor));

    state.Builder->CreateBr(headerBB);
    state.Builder->SetInsertPoint(headerBB);

    llvm::PHINode *idxPhi = state.Builder->CreatePHI(i32Ty, 2, "us.idx");
    idxPhi->addIncoming(zero, preheaderBB);
    llvm::Value *cond =
        state.Builder->CreateICmpSLT(idxPhi, countVal, "us.cond");
    state.Builder->CreateCondBr(cond, bodyBB, afterBB);

    state.Builder->SetInsertPoint(bodyBB);
    emitSubTickBody(state, idxPhi, countVal);
    llvm::BasicBlock *bodyEndBB = state.Builder->GetInsertBlock();
    llvm::Value *nextIdx = state.Builder->CreateAdd(idxPhi, one, "us.next");
    idxPhi->addIncoming(nextIdx, bodyEndBB);
    state.Builder->CreateBr(headerBB);

    state.Builder->SetInsertPoint(afterBB);
  } else {
    auto it = state.NamedValues.find(Schedule.phaseStateFieldName);
    if ((it == state.NamedValues.end() || !it->second.first) &&
        state.globalExists(Schedule.phaseStateFieldName)) {
      state.NamedValues[Schedule.phaseStateFieldName] =
          state.getGlobal(Schedule.phaseStateFieldName);
      it = state.NamedValues.find(Schedule.phaseStateFieldName);
    }
    if (it == state.NamedValues.end() || !it->second.first) {
      headerBB->eraseFromParent();
      bodyBB->eraseFromParent();
      afterBB->eraseFromParent();
      // Fallback if state field is unavailable: execute once
      for (auto &expr : Expressions) {
        expr->codegen(state);
      }
      return {nullptr, std::nullopt};
    }

    llvm::Value *phasePtr = it->second.first;
    if (Schedule.useInt64Phase) {
      llvm::Type *i64Ty = llvm::Type::getInt64Ty(*state.TheContext);
      llvm::Value *initPhase =
          state.Builder->CreateLoad(i64Ty, phasePtr, "us.phase.init");
      llvm::Value *stepCVal = llvm::ConstantInt::get(i64Ty, Schedule.stepC);
      llvm::Value *stepDVal = llvm::ConstantInt::get(i64Ty, Schedule.stepD);

      state.Builder->CreateBr(headerBB);
      state.Builder->SetInsertPoint(headerBB);

      llvm::PHINode *phasePhi = state.Builder->CreatePHI(i64Ty, 2, "us.phase");
      phasePhi->addIncoming(initPhase, preheaderBB);
      llvm::Value *cond =
          state.Builder->CreateICmpSLT(phasePhi, stepCVal, "us.cond");
      state.Builder->CreateCondBr(cond, bodyBB, afterBB);

      state.Builder->SetInsertPoint(bodyBB);
      emitSubTickBody(state, nullptr, nullptr);
      llvm::BasicBlock *bodyEndBB = state.Builder->GetInsertBlock();
      llvm::Value *nextPhase =
          state.Builder->CreateAdd(phasePhi, stepDVal, "us.phase.step");
      phasePhi->addIncoming(nextPhase, bodyEndBB);
      state.Builder->CreateBr(headerBB);

      state.Builder->SetInsertPoint(afterBB);
      llvm::Value *remPhase =
          state.Builder->CreateSub(phasePhi, stepCVal, "us.phase.rem");
      state.Builder->CreateStore(remPhase, phasePtr);
    } else {
      llvm::Type *dblTy = state.realType();
      llvm::Value *initPhase =
          state.Builder->CreateLoad(dblTy, phasePtr, "us.phase.init");
      llvm::Value *stepCVal =
          llvm::ConstantFP::get(dblTy, Schedule.chainRate);
      llvm::Value *stepCThreshold =
          llvm::ConstantFP::get(dblTy, Schedule.chainRate - 1e-9);
      llvm::Value *stepDVal =
          llvm::ConstantFP::get(dblTy, Schedule.domainRate);

      state.Builder->CreateBr(headerBB);
      state.Builder->SetInsertPoint(headerBB);

      llvm::PHINode *phasePhi = state.Builder->CreatePHI(dblTy, 2, "us.phase");
      phasePhi->addIncoming(initPhase, preheaderBB);
      llvm::Value *cond = state.Builder->CreateFCmpOLT(
          phasePhi, stepCThreshold, "us.cond");
      state.Builder->CreateCondBr(cond, bodyBB, afterBB);

      state.Builder->SetInsertPoint(bodyBB);
      emitSubTickBody(state, nullptr, nullptr);
      llvm::BasicBlock *bodyEndBB = state.Builder->GetInsertBlock();
      llvm::Value *nextPhase =
          state.Builder->CreateFAdd(phasePhi, stepDVal, "us.phase.step");
      phasePhi->addIncoming(nextPhase, bodyEndBB);
      state.Builder->CreateBr(headerBB);

      state.Builder->SetInsertPoint(afterBB);
      llvm::Value *remPhase =
          state.Builder->CreateFSub(phasePhi, stepCVal, "us.phase.rem");
      state.Builder->CreateStore(remPhase, phasePtr);
    }
  }

  emitPostLoopUpdate(state);
  return {nullptr, std::nullopt};
}

bool UpsampleExprAST::writesTo(const std::string &varName) const {
  for (const auto &expr : Expressions) {
    if (expr->writesTo(varName))
      return true;
  }
  return false;
}

namespace {

// Buffer state lives in globals (root buffers) or in the current function's
// named values.
llvm::Value *findBufferState(StrideCompiler &state, const std::string &name,
                             llvm::Type **type = nullptr) {
  auto it = state.NamedValues.find(name);
  if (it != state.NamedValues.end()) {
    if (type) {
      *type = it->second.second.value_or(nullptr);
    }
    return it->second.first;
  }
  if (state.globalExists(name)) {
    auto global = state.getGlobal(name);
    if (type) {
      *type = global.second.value_or(nullptr);
    }
    return global.first;
  }
  return nullptr;
}

bool reportBufferErrors(StrideCompiler &state, const BufferSpec &spec) {
  for (const auto &error : spec.errors) {
    state.LogError(error.c_str());
  }
  return spec.valid();
}

} // namespace

BufferPushExprAST::BufferPushExprAST(BufferSpec spec,
                                     std::unique_ptr<ExprAST> valueExpr)
    : Spec(std::move(spec)), ValueExpr(std::move(valueExpr)) {}

bool BufferPushExprAST::writesTo(const std::string &varName) const {
  return varName == Spec.name || varName == Spec.readyName() ||
         varName == Spec.indexName() || varName == Spec.countName() ||
         varName == Spec.sinceName() ||
         (Spec.hasTriggerEntity() && varName == Spec.flushName());
}

// Per pushed sample:
//   if flush pending: index = count = since = 0      (trigger block only)
//   store X at [index] (and at [index + capacity] when mirrored)
//   index = (index + 1) wrapped, count = min(count + 1, capacity), since += 1
//   ready |= (count >= frameSize && since >= hop) || trigger  (a trigger,
//            turned off at the end of the domain tick)
//   since = ready ? 0 : since;  flush pending = trigger
// The flush is deferred to the next push so the reaction that runs in this
// tick still reads the partial frame.
std::pair<llvm::Value *, std::optional<llvm::Type *>>
BufferPushExprAST::codegen(StrideCompiler &state) {
  if (!ValueExpr || !reportBufferErrors(state, Spec)) {
    return {nullptr, std::nullopt};
  }
  auto valResult = ValueExpr->codegen(state);
  llvm::Value *val = valResult.first;
  auto valType = valResult.second;
  if (!val) {
    return {nullptr, std::nullopt};
  }

  llvm::Type *bufType = nullptr;
  llvm::Value *bufPtr = findBufferState(state, Spec.name, &bufType);
  llvm::Value *indexPtr = findBufferState(state, Spec.indexName());
  llvm::Value *countPtr = findBufferState(state, Spec.countName());
  llvm::Value *sincePtr = findBufferState(state, Spec.sinceName());
  llvm::Value *readyPtr = findBufferState(state, Spec.readyName());
  if (!bufPtr || !bufType || !bufType->isArrayTy() || !indexPtr ||
      !countPtr || !sincePtr || !readyPtr) {
    return {state.LogErrorV(("Missing storage for buffer: " + Spec.name).c_str()),
            std::nullopt};
  }
  llvm::Value *flushPtr = nullptr;
  llvm::Value *triggerPtr = nullptr;
  llvm::Type *triggerType = nullptr;
  if (Spec.hasTriggerEntity()) {
    flushPtr = findBufferState(state, Spec.flushName());
    triggerPtr = findBufferState(state, Spec.triggerEntity, &triggerType);
    if (!flushPtr || !triggerPtr) {
      return {state.LogErrorV(("Unknown trigger '" + Spec.triggerEntity +
                               "' for buffer: " + Spec.name)
                                  .c_str()),
              std::nullopt};
    }
  }

  auto &B = *state.Builder;
  llvm::Type *i1Ty = llvm::Type::getInt1Ty(*state.TheContext);
  llvm::Type *i32Ty = llvm::Type::getInt32Ty(*state.TheContext);
  auto i32 = [&](int v) { return llvm::ConstantInt::get(i32Ty, v); };

  llvm::Type *elemTy = bufType->getArrayElementType();
  if (val->getType()->isPointerTy()) {
    llvm::Type *loadTy = valType.has_value() && valType.value()
                             ? valType.value()
                             : elemTy;
    val = B.CreateLoad(loadTy, val, "buf_val");
  }
  if (val->getType() != elemTy) {
    if (elemTy->isFloatingPointTy() && val->getType()->isIntegerTy()) {
      val = B.CreateSIToFP(val, elemTy, "val_fp");
    } else if (elemTy->isIntegerTy() && val->getType()->isFloatingPointTy()) {
      val = B.CreateFPToSI(val, elemTy, "val_int");
    } else if (elemTy->isFloatingPointTy() &&
               val->getType()->isFloatingPointTy()) {
      val = B.CreateFPCast(val, elemTy, "val_fpcast");
    } else if (elemTy->isIntegerTy() && val->getType()->isIntegerTy()) {
      val = B.CreateIntCast(val, elemTy, true, "val_intcast");
    }
  }

  llvm::Value *index = B.CreateLoad(i32Ty, indexPtr, "buf_idx");
  llvm::Value *count = B.CreateLoad(i32Ty, countPtr, "buf_cnt");
  llvm::Value *since = B.CreateLoad(i32Ty, sincePtr, "buf_since");
  if (flushPtr) {
    llvm::Value *flush = B.CreateLoad(i1Ty, flushPtr, "buf_flush");
    index = B.CreateSelect(flush, i32(0), index, "buf_idx");
    count = B.CreateSelect(flush, i32(0), count, "buf_cnt");
    since = B.CreateSelect(flush, i32(0), since, "buf_since");
  }

  auto storeAt = [&](llvm::Value *slot) {
    llvm::Value *elemPtr =
        B.CreateInBoundsGEP(bufType, bufPtr, {i32(0), slot}, "buf_elem");
    B.CreateStore(val, elemPtr);
  };
  storeAt(index);
  if (Spec.mirrored) {
    storeAt(B.CreateAdd(index, i32(Spec.capacity), "buf_mirror_idx"));
  }

  llvm::Value *nextIndex = B.CreateAdd(index, i32(1), "next_idx");
  nextIndex = B.CreateSelect(B.CreateICmpEQ(nextIndex, i32(Spec.capacity)),
                             i32(0), nextIndex, "wrapped_idx");
  B.CreateStore(nextIndex, indexPtr);

  count = B.CreateAdd(count, i32(1), "inc_cnt");
  count = B.CreateSelect(B.CreateICmpUGT(count, i32(Spec.capacity)),
                         i32(Spec.capacity), count, "capped_cnt");
  B.CreateStore(count, countPtr);

  since = B.CreateAdd(since, i32(1), "inc_since");
  llvm::Value *ready = B.CreateAnd(
      B.CreateICmpUGE(count, i32(Spec.frameSize), "has_frame"),
      B.CreateICmpUGE(since, i32(Spec.hop), "hop_done"), "frame_ready");
  if (triggerPtr) {
    if (!triggerType || triggerType->isArrayTy()) {
      triggerType = i1Ty;
    }
    llvm::Value *trigger = B.CreateLoad(triggerType, triggerPtr, "buf_trig");
    if (!trigger->getType()->isIntegerTy(1)) {
      trigger = trigger->getType()->isFloatingPointTy()
                    ? B.CreateFCmpONE(
                          trigger, llvm::ConstantFP::get(trigger->getType(), 0.0))
                    : B.CreateICmpNE(
                          trigger, llvm::ConstantInt::get(trigger->getType(), 0));
    }
    ready = B.CreateOr(ready, trigger, "frame_ready");
    B.CreateStore(trigger, flushPtr);
  }
  since = B.CreateSelect(ready, i32(0), since, "next_since");
  B.CreateStore(since, sincePtr);
  // `ready` is a trigger: it turns off at the end of the domain tick, so
  // further pushes in the same tick must not clear it.
  B.CreateStore(B.CreateOr(B.CreateLoad(i1Ty, readyPtr, "was_ready"), ready),
                readyPtr);

  return {val, elemTy};
}

BufferViewExprAST::BufferViewExprAST(BufferSpec spec) : Spec(std::move(spec)) {}

// The frame holds min(count, frameSize) valid samples starting at element 0.
// Mirrored: the newest n samples are contiguous at [index + capacity - n].
// Not mirrored (frameSize == hop, hop divides capacity): the frame is the
// last completed hop-aligned block, which is also what a DMA ping-pong
// consumer reads while the other half is being written.
std::pair<llvm::Value *, std::optional<llvm::Type *>>
BufferViewExprAST::codegen(StrideCompiler &state) {
  if (!reportBufferErrors(state, Spec)) {
    return {nullptr, std::nullopt};
  }
  llvm::Type *bufType = nullptr;
  llvm::Value *bufPtr = findBufferState(state, Spec.name, &bufType);
  llvm::Value *indexPtr = findBufferState(state, Spec.indexName());
  llvm::Value *countPtr = findBufferState(state, Spec.countName());
  if (!bufPtr || !bufType || !bufType->isArrayTy() || !indexPtr ||
      !countPtr) {
    return {state.LogErrorV(("Missing storage for buffer: " + Spec.name).c_str()),
            std::nullopt};
  }

  auto &B = *state.Builder;
  llvm::Type *i32Ty = llvm::Type::getInt32Ty(*state.TheContext);
  auto i32 = [&](int v) { return llvm::ConstantInt::get(i32Ty, v); };

  llvm::Value *index = B.CreateLoad(i32Ty, indexPtr, "view_idx");
  llvm::Value *count = B.CreateLoad(i32Ty, countPtr, "view_cnt");
  llvm::Value *partial = B.CreateICmpULT(count, i32(Spec.frameSize), "partial");
  llvm::Value *start = nullptr;
  if (Spec.mode == BufferSpec::Mode::Table) {
    start = i32(0);
  } else if (Spec.mirrored) {
    llvm::Value *n =
        B.CreateSelect(partial, count, i32(Spec.frameSize), "view_len");
    start = B.CreateSub(B.CreateAdd(index, i32(Spec.capacity)), n,
                        "view_start");
  } else {
    llvm::Value *blockEnd = B.CreateMul(
        B.CreateUDiv(index, i32(Spec.hop)), i32(Spec.hop), "block_end");
    start = B.CreateAdd(blockEnd, i32(Spec.capacity - Spec.frameSize));
    start = B.CreateSelect(B.CreateICmpUGE(start, i32(Spec.capacity)),
                           B.CreateSub(start, i32(Spec.capacity)), start);
    // A partial frame was written from 0 since the last flush.
    start = B.CreateSelect(partial, i32(0), start, "view_start");
  }
  llvm::Value *viewPtr =
      B.CreateInBoundsGEP(bufType, bufPtr, {i32(0), start}, "buf_view");
  return {viewPtr, bufType->getArrayElementType()};
}

BufferFrameCopyExprAST::BufferFrameCopyExprAST(BufferSpec spec,
                                               std::string destination)
    : Spec(std::move(spec)), Destination(std::move(destination)) {}

bool BufferFrameCopyExprAST::writesTo(const std::string &varName) const {
  return varName == Destination;
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
BufferFrameCopyExprAST::codegen(StrideCompiler &state) {
  auto [framePtr, elemType] = BufferViewExprAST(Spec).codegen(state);
  if (!framePtr || !elemType.has_value()) {
    return {nullptr, std::nullopt};
  }
  llvm::Type *destType = nullptr;
  llvm::Value *destPtr = findBufferState(state, Destination, &destType);
  if (!destPtr || !destType || !destType->isArrayTy() ||
      destType->getArrayElementType() != elemType.value() ||
      destType->getArrayNumElements() !=
          static_cast<uint64_t>(Spec.frameSize)) {
    return {state.LogErrorV(("'" + Destination + "' must be an array of " +
                             std::to_string(Spec.frameSize) +
                             " elements of the type of buffer '" + Spec.name +
                             "'")
                                .c_str()),
            std::nullopt};
  }
  state.Builder->CreateMemCpy(destPtr, llvm::MaybeAlign(), framePtr,
                              llvm::MaybeAlign(),
                              llvm::ConstantExpr::getSizeOf(destType));
  return {nullptr, std::nullopt};
}

void BufferPushExprAST::collectReferencedVars(
    std::set<std::string> &readVars, std::set<std::string> &writeVars,
    std::set<std::string> &portProps) const {
  if (!Spec.name.empty()) {
    writeVars.insert(Spec.name);
  }
  if (ValueExpr) {
    ValueExpr->collectReferencedVars(readVars, writeVars, portProps);
  }
}

void BufferFrameCopyExprAST::collectReferencedVars(
    std::set<std::string> &readVars, std::set<std::string> &writeVars,
    std::set<std::string> &portProps) const {
  if (!Destination.empty()) {
    writeVars.insert(Destination);
  }
  if (!Spec.name.empty()) {
    readVars.insert(Spec.name);
  }
}

void BinaryExprAST::collectReferencedVars(
    std::set<std::string> &readVars, std::set<std::string> &writeVars,
    std::set<std::string> &portProps) const {
  if (Op == '=') {
    if (auto *varLHS = dynamic_cast<VariableExprAST *>(LHS.get())) {
      writeVars.insert(varLHS->getName());
      for (const auto &idx : varLHS->getIndices()) {
        if (std::holds_alternative<std::string>(idx)) {
          readVars.insert(std::get<std::string>(idx));
        }
      }
    } else if (LHS) {
      LHS->collectReferencedVars(readVars, writeVars, portProps);
    }
  } else if (LHS) {
    LHS->collectReferencedVars(readVars, writeVars, portProps);
  }
  if (RHS) {
    RHS->collectReferencedVars(readVars, writeVars, portProps);
  }
}
