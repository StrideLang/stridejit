#include "stride/stridejit/exprast.hpp"
#include "stride/stridejit/stridecompiler.hpp"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/IRBuilder.h"

#include "stride/parser/ast.h"
#include "stride/utils/logger.h"

using namespace strd;

ExprAST::ExprAST() {}

void ExprAST::setLocationFrom(const std::shared_ptr<AST> &node) {
  if (node) {
    m_line = node->getLine();
    m_column = node->getColumn();
    m_relativeFilename = node->getRelativeFilename();
    m_absoluteFilename = node->getAbsoluteFilename();
  }
}

std::string ExprAST::locationText() const {
  if (m_line <= 0) {
    return "?";
  }
  std::string text = m_relativeFilename.empty() ? "" : m_relativeFilename + ":";
  text += std::to_string(m_line);
  if (m_column > 0) {
    text += ":" + std::to_string(m_column);
  }
  return text;
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
UnsupportedExprAST::codegen(StrideCompiler &state) {
  LOG_ERROR() << locationText() << ": can't generate code for " << m_source
              << std::endl;
  ++state.compileErrors;
  // A value, so that what uses it still generates; the module is discarded
  llvm::Type *type = state.realType();
  return {llvm::PoisonValue::get(type), type};
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
StringExprAST::codegen(StrideCompiler &state) {
  llvm::Value *strGlobal =
      state.Builder->CreateGlobalStringPtr(Val, "str_lit", 0, state.TheModule.get());
  llvm::Type *stringTy = state.typesMap[DataTypes::String];
  llvm::Value *lenVal = llvm::ConstantInt::get(
      llvm::Type::getInt32Ty(*state.TheContext), Val.size());
  llvm::Value *strStruct = llvm::UndefValue::get(stringTy);
  strStruct = state.Builder->CreateInsertValue(strStruct, strGlobal, 0);
  strStruct = state.Builder->CreateInsertValue(strStruct, lenVal, 1);
  return {strStruct, stringTy};
}
