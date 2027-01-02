
#include "llvm/IR/Module.h"
#include "stride/utils/logger.h"
#include <iostream>

#include "stride/stridejit/numberexprast.hpp"
#include "stride/stridejit/stridecompiler.hpp"

using namespace strd;
// ----------------------

std::pair<llvm::Value *, std::optional<llvm::Type *>>
RealExprAST::codegen(StrideCompiler &state) {
  llvm::Type *type = state.typesMap[DataTypes::Real];
  if (typecast.size() > 0) {
    auto info = state.getDataTypeInfo(typecast);
    if (info.isInteger()) {
      auto *intType = state.getLLVMTypeForDataType(info);
      return {llvm::ConstantInt::get(intType, static_cast<int64_t>(Val),
                                     info.isSigned),
              intType};
    } else if (info.isFloat()) {
      type = state.getLLVMTypeForDataType(info);
    }
  }
  return {llvm::ConstantFP::get(type, Val), type};
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
IntExprAST::codegen(StrideCompiler &state) {
  if (typecast.size() > 0) {
    auto info = state.getDataTypeInfo(typecast);
    if (info.isFloat()) {
      auto *floatType = state.getLLVMTypeForDataType(info);
      // Unsigned literals (0xFFFF_FFFF_FFFF_FFFFu64) keep the bits of the
      // value in Val
      double value = Signed ? double(Val) : double(static_cast<uint64_t>(Val));
      return {llvm::ConstantFP::get(floatType, value), floatType};
    } else if (info.isInteger()) {
      auto *intType = state.getLLVMTypeForDataType(info);
      return {llvm::ConstantInt::get(intType, static_cast<uint64_t>(Val),
                                     info.isSigned),
              intType};
    }
  }
  if (untypedLiteral) {
    // Literals without a suffix have the size the framework gives Int
    auto info = state.getDataTypeInfo(dataType);
    if (info.isInteger()) {
      auto *intType = state.getLLVMTypeForDataType(info);
      return {llvm::ConstantInt::get(intType, static_cast<uint64_t>(Val),
                                     info.isSigned),
              intType};
    }
  }
  if (NumBits == 64) {
    return {llvm::ConstantInt::get(*state.TheContext,
                                   llvm::APInt(NumBits, Val, Signed)),
            llvm::Type::getInt64Ty(*state.TheContext)};
  } else if (NumBits == 32) {
    return {llvm::ConstantInt::get(
                *state.TheContext,
                llvm::APInt(NumBits, static_cast<int32_t>(Val), Signed)),
            llvm::Type::getInt32Ty(*state.TheContext)};
  }
  LOG_ERROR() << locationText() << ": integer literal " << Val << " has "
              << static_cast<int>(NumBits)
              << " bits; only 32 and 64 are supported" << std::endl;
  return {nullptr, nullptr};
}


std::vector<std::variant<size_t, std::string>>
VariableExprAST::getIndices() const {
  return Indeces;
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
VariableExprAST::codegen(StrideCompiler &state) {
  // Look this variable up in the function.
  llvm::Value *V{nullptr};
  std::optional<llvm::Type *> T;
  if (state.NamedValues.find(Name) != state.NamedValues.end()) {
    V = state.NamedValues[Name].first;
    assert(state.NamedValues[Name].second.has_value());
    T = state.NamedValues[Name].second;
  } else if (state.globalExists(Name)) {
    auto global = state.getGlobal(Name);
    V = global.first;
    T = global.second;
  }
  if (!V)
    return {state.unknownVariable(Name, locationText()), std::nullopt};
  const std::string unknownIndex = state.findUnknownIndex(Indeces);
  if (!unknownIndex.empty())
    return {state.unknownVariable(unknownIndex, locationText()), std::nullopt};
  //  return
  //  state.Builder->CreateLoad(llvm::Type::getDoubleTy(*state.TheContext),
  //                                   V, Name.c_str());
  if (typecast.size() > 0 && !V->getType()->isPointerTy()) {
    V = state.convertToDataType(V, dataType, typecast);
  }
  return {V, T};
}

llvm::Value *strd::loadConditionValue(ExprAST &expr, StrideCompiler &state) {
  auto [value, type] = expr.codegen(state);
  if (!value) {
    return nullptr;
  }
  llvm::Type *boolTy = llvm::Type::getInt1Ty(*state.TheContext);
  if (!value->getType()->isPointerTy()) {
    return value;
  }
  llvm::Type *rawTy = type.value_or(boolTy);
  llvm::Type *elemTy = rawTy->isArrayTy() ? rawTy->getArrayElementType() : rawTy;
  // A variable comes back as the address of the whole array
  if (auto *varExpr = dynamic_cast<VariableExprAST *>(&expr)) {
    auto indices = varExpr->getIndices();
    if (!indices.empty()) {
      return state.createCheckedArrayLoad(rawTy, value, indices,
                                          varExpr->getName(),
                                          varExpr->getIndexDataType());
    }
  }
  return state.Builder->CreateLoad(elemTy, value, "cond");
}

void ResetExprAST::collectReferencedVars(std::set<std::string> &readVars,
                                         std::set<std::string> &writeVars,
                                         std::set<std::string> &portProps) const {
  if (!Name.empty()) {
    writeVars.insert(Name);
  }
  if (Condition) {
    Condition->collectReferencedVars(readVars, writeVars, portProps);
  }
  for (const auto &e : Expressions) {
    if (e) {
      e->collectReferencedVars(readVars, writeVars, portProps);
    }
  }
}

void DownsampleExprAST::collectReferencedVars(
    std::set<std::string> &readVars, std::set<std::string> &writeVars,
    std::set<std::string> &portProps) const {
  for (const auto &e : Expressions) {
    if (e) {
      e->collectReferencedVars(readVars, writeVars, portProps);
    }
  }
}

void UpsampleExprAST::collectReferencedVars(
    std::set<std::string> &readVars, std::set<std::string> &writeVars,
    std::set<std::string> &portProps) const {
  for (const auto &e : Expressions) {
    if (e) {
      e->collectReferencedVars(readVars, writeVars, portProps);
    }
  }
}
