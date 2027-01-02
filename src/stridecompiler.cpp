#include "stride/utils/logger.h"
#include <functional>
#include <iostream>

#include "stride/parser/arraynode.h"
#include "stride/parser/entitynode.h"
#include "stride/parser/memberaccessnode.h"
#include "stride/stridejit/bufferspec.hpp"
#include "stride/stridejit/stride_status.h"
#include "stride/stridejit/stridecompiler.hpp"
#include "stride/utils/astfunctions.h"
#include "stride/utils/astquery.h"

// #include "llvm/ADT/APFloat.h"
// #include "llvm/ADT/STLExtras.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Type.h"
// #include "llvm/IR/Verifier.h"

extern "C" {
EXPORT double __stride_Greater_d_dd(double a, double b) {
  return a > b ? 1.0 : 0.0;
}
}

using namespace strd;

StrideCompiler::StrideCompiler() {
  TheContext = std::make_unique<llvm::LLVMContext>();
#if LLVM_VERSION_MAJOR < 15
  TheContext->enableOpaquePointers();
#endif
  TheModule = std::make_unique<llvm::Module>("StrideJit", *this->TheContext);
  Builder = std::make_unique<llvm::IRBuilder<>>(*this->TheContext);

  // TODO these should not be hardcoded here, but defined in the platform stride
  // files
  BinopPrecedence['='] = 2;
  BinopPrecedence['<'] = 10;
  BinopPrecedence['+'] = 20;
  BinopPrecedence['-'] = 20;
  BinopPrecedence['*'] = 40; // highest.

  // Builtin data types. registerDataTypes() replaces them with the
  // declarations of the framework.
  for (const auto &name :
       {"Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16", "UInt32",
        "UInt64", "Float32", "Float64", "Switch", "String", "Int", "UInt",
        "Real", "Size"}) {
    auto info = DataTypes::builtin(name);
    dataTypes[name] = info;
    typesMap[name] = getLLVMTypeForDataType(info);
  }

  typesMap[""] = llvm::Type::getVoidTy(*TheContext);
}

StrideCompiler::~StrideCompiler() {
  // The debug emitter's DIBuilder untracks metadata owned by TheContext, so
  // it must go first. Members are destroyed in reverse order of declaration,
  // which would destroy it after the context.
  debugEmitter.reset();
}

llvm::Type *
StrideCompiler::getLLVMTypeForDataType(const DataTypes::Info &info) {
  switch (info.kind) {
  case DataTypes::Kind::Integer:
    return llvm::Type::getIntNTy(*TheContext, info.bits);
  case DataTypes::Kind::Float:
    return info.bits == 32 ? llvm::Type::getFloatTy(*TheContext)
                           : llvm::Type::getDoubleTy(*TheContext);
  case DataTypes::Kind::Switch:
    return llvm::Type::getInt1Ty(*TheContext);
  case DataTypes::Kind::String:
    return llvm::StructType::get(*TheContext,
                                 {llvm::PointerType::get(*TheContext, 0),
                                  llvm::Type::getInt32Ty(*TheContext)});
  case DataTypes::Kind::Unknown:
    break;
  }
  return nullptr;
}

void StrideCompiler::registerDataTypes(ASTNode tree) {
  if (!tree) {
    return;
  }
  for (const auto &node : tree->getChildren()) {
    if (node->getNodeType() != AST::Declaration) {
      continue;
    }
    auto decl = std::static_pointer_cast<DeclarationNode>(node);
    // Aliases of data types (alias Int { entity: Int32 }) get the LLVM type
    // of the type they stand for
    if (decl->getEntityType() != "frameworkDataType" &&
        decl->getEntityType() != "alias") {
      continue;
    }
    auto info = DataTypes::resolve(decl->getName(), tree);
    if (auto *type = getLLVMTypeForDataType(info)) {
      dataTypes[decl->getName()] = info;
      typesMap[decl->getName()] = type;
    }
  }
}

DataTypes::Info StrideCompiler::getDataTypeInfo(const std::string &name) {
  auto it = dataTypes.find(name);
  if (it != dataTypes.end()) {
    return it->second;
  }
  DataTypes::Info info;
  info.name = name;
  return info;
}

std::string
StrideCompiler::getDataTypeName(std::shared_ptr<strd::DeclarationNode> decl) {
  if (!decl) {
    return std::string();
  }
  if (decl->getEntityType() == "switch" || decl->getEntityType() == "trigger" ||
      decl->getEntityType() == "reaction") {
    return DataTypes::Switch;
  }
  if (decl->getEntityType() == "string") {
    return DataTypes::String;
  }
  auto typeNode = decl->getPropertyValue("type");
  if (typeNode && typeNode->getNodeType() == AST::Entity) {
    return ASTQuery::getNodeName(typeNode);
  }
  return std::string();
}

llvm::Value *StrideCompiler::convertValue(llvm::Value *V, llvm::Type *toType,
                                          bool fromSigned, bool toSigned) {
  if (!V || !toType) {
    return V;
  }
  llvm::Type *fromType = V->getType();
  if (fromType == toType) {
    return V;
  }
  if (fromType->isIntegerTy() && toType->isIntegerTy()) {
    if (toType->isIntegerTy(1)) {
      return Builder->CreateICmpNE(V, llvm::ConstantInt::get(fromType, 0),
                                   "tobool");
    }
    if (fromType->isIntegerTy(1)) {
      return Builder->CreateZExt(V, toType, "frombool");
    }
    return Builder->CreateIntCast(V, toType, fromSigned, "intcast");
  }
  if (fromType->isIntegerTy() && toType->isFloatingPointTy()) {
    if (fromSigned && !fromType->isIntegerTy(1)) {
      return Builder->CreateSIToFP(V, toType, "sitofp");
    }
    return Builder->CreateUIToFP(V, toType, "uitofp");
  }
  if (fromType->isFloatingPointTy() && toType->isIntegerTy()) {
    if (toType->isIntegerTy(1)) {
      return Builder->CreateFCmpUNE(V, llvm::ConstantFP::get(fromType, 0.0),
                                    "tobool");
    }
    if (toSigned) {
      return Builder->CreateFPToSI(V, toType, "fptosi");
    }
    return Builder->CreateFPToUI(V, toType, "fptoui");
  }
  if (fromType->isFloatingPointTy() && toType->isFloatingPointTy()) {
    return Builder->CreateFPCast(V, toType, "fpcast");
  }
  return V;
}

llvm::Value *StrideCompiler::convertToDataType(llvm::Value *V,
                                               const std::string &fromDataType,
                                               const std::string &toDataType) {
  if (!V || toDataType.empty()) {
    return V;
  }
  auto toInfo = getDataTypeInfo(toDataType);
  if (!toInfo.isNumeric() && toInfo.kind != DataTypes::Kind::Switch) {
    return V;
  }
  bool fromSigned = true;
  if (!fromDataType.empty()) {
    auto fromInfo = getDataTypeInfo(fromDataType);
    if (fromInfo.valid()) {
      fromSigned = fromInfo.isSigned;
    }
  }
  return convertValue(V, getLLVMTypeForDataType(toInfo), fromSigned,
                      toInfo.isSigned);
}

void StrideCompiler::addDynamicDomainField(ASTNode domainNode,
                                           const std::string &name,
                                           llvm::Type *type,
                                           llvm::Constant *defaultVal) {
  if (domainNode) {
    dynamicDomainFields[domainNode].push_back({name, type, defaultVal});
  }
}

std::optional<ExternalFunction> StrideCompiler::getExternalFunction(
    std::string strideName, llvm::Type *returnType,
    std::vector<llvm::Type *> argTypes, bool allowConversion) {
  std::optional<ExternalFunction> out;
  // Without an exact match, the candidate the arguments widen to with the
  // fewest conversions (an integer becomes a real, a float a double), so
  // [Real, Int] picks the Real variant whatever order variants are declared
  // in. A narrowing candidate (a real passed as an integer) is only used when
  // nothing widens.
  int bestWidenings = -1;
  auto widenings = [](llvm::FunctionType *fType,
                      const std::vector<llvm::Type *> &args) {
    int count = 0;
    for (size_t i = 0; i < args.size(); i++) {
      llvm::Type *arg = args[i];
      llvm::Type *param = fType->getParamType(i);
      if (arg == param) {
        continue;
      }
      bool widens = (arg->isIntegerTy() && !arg->isIntegerTy(1) &&
                     param->isFloatingPointTy()) ||
                    (arg->isFloatTy() && param->isDoubleTy());
      if (!widens) {
        return -1;
      }
      count++;
    }
    return count;
  };
  for (const auto &externFunc : functionMap) {
    if (externFunc.first == strideName) {
      for (const auto &candidate : externFunc.second) {
        if (candidate.isConstrainedList) {
          if (!returnType ||
              candidate.llvmFunctionType->getReturnType() == returnType) {
            size_t prefixCount = candidate.prefixTypes.size();
            if (argTypes.size() >= prefixCount) {
              bool prefixMatch = true;
              for (size_t p = 0; p < prefixCount; ++p) {
                if (argTypes[p] != candidate.prefixTypes[p]) {
                  prefixMatch = false;
                  break;
                }
              }
              int nVarArgs = static_cast<int>(argTypes.size() - prefixCount);
              if (prefixMatch && nVarArgs >= candidate.minItems &&
                  (candidate.maxItems < 0 || nVarArgs <= candidate.maxItems)) {
                bool allTypesMatch = true;
                if (!candidate.variadicTypes.empty()) {
                  for (size_t i = prefixCount; i < argTypes.size(); ++i) {
                    bool matchedOne = false;
                    for (auto *allowedTy : candidate.variadicTypes) {
                      if (argTypes[i] == allowedTy) {
                        matchedOne = true;
                        break;
                      }
                    }
                    if (!matchedOne) {
                      allTypesMatch = false;
                      break;
                    }
                  }
                } else if (candidate.elemType) {
                  for (size_t i = prefixCount; i < argTypes.size(); ++i) {
                    if (argTypes[i] != candidate.elemType) {
                      allTypesMatch = false;
                      break;
                    }
                  }
                }
                if (allTypesMatch) {
                  LOG_DEBUG()
                      << "Found variadic external candidate for " << strideName
                      << " with " << nVarArgs << " varargs" << std::endl;
                  return candidate;
                }
              }
            }
          }
          continue;
        }
        llvm::FunctionType *llvmFType = candidate.llvmFunctionType;
        //        LOG_INFO() << llvmFType->getReturnType() << std::endl;
        if (llvmFType->getReturnType() == returnType) {
          if (argTypes.size() == llvmFType->getNumParams()) {
            bool allTypesMatch = true;
            for (int i = 0; i < argTypes.size(); i++) {
              if (argTypes[i] != llvmFType->getParamType(i)) {
                LOG_DEBUG() << "Type mismatch for " << strideName << " arg "
                            << i << std::endl;
                allTypesMatch = false;
                break;
              }
            }
            if (allTypesMatch) {
              LOG_DEBUG() << "Found external candidate for " << strideName
                          << std::endl;
              return candidate;
            }
            int count = widenings(llvmFType, argTypes);
            if (count >= 0 && (bestWidenings < 0 || count < bestWidenings)) {
              out = candidate;
              bestWidenings = count;
            } else if (!out) {
              out = candidate;
            }
          } else {
            LOG_DEBUG() << "Param count mismatch for " << strideName
                        << " expected " << llvmFType->getNumParams() << " got "
                        << argTypes.size() << std::endl;
          }
        } else {
          LOG_DEBUG() << "Return type mismatch for " << strideName << std::endl;
        }
      }
    }
  }

  return out;
}

std::string StrideCompiler::callableSymbol(const DeclarationNode *decl,
                                           const std::string &name) {
  auto key = std::make_pair(decl, name);
  auto known = m_callableSymbols.find(key);
  if (known != m_callableSymbols.end()) {
    return known->second;
  }
  std::string symbol = name;
  for (int n = 1;; n++) {
    auto owner = m_callableSymbolOwners.find(symbol);
    if (owner == m_callableSymbolOwners.end() || owner->second == decl) {
      break;
    }
    symbol = name + "_" + std::to_string(n);
  }
  m_callableSymbolOwners[symbol] = decl;
  m_callableSymbols[key] = symbol;
  return symbol;
}

llvm::Function *StrideCompiler::getFunctionInModule(std::string Name) {
  // First, see if the function has already been added to the current module.
  if (auto *F = TheModule->getFunction(Name))
    return F;
  // If not, check whether we can codegen the declaration from some existing
  // prototype.
  auto FI = FunctionProtos.find(Name);
  if (FI != FunctionProtos.end())
    return FI->second->codegen(*this);
  // If no existing prototype exists, return null.
  return nullptr;
}

llvm::AllocaInst *
StrideCompiler::CreateEntryBlockAlloca(llvm::Function *TheFunction,
                                       llvm::StringRef VarName,
                                       llvm::Type *dataType) {
  if (!dataType || dataType->isVoidTy()) {
    dataType = realType();
  }
  llvm::IRBuilder<> TmpB(&TheFunction->getEntryBlock(),
                         TheFunction->getEntryBlock().begin());
  auto *Alloca = TmpB.CreateAlloca(dataType, nullptr, VarName);
  pointerElementTypes[Alloca] = dataType;
  return Alloca;
}

bool StrideCompiler::canReadIndex(const std::string &name) const {
  return NamedValues.find(name) != NamedValues.end() ||
         (TheModule && TheModule->getGlobalVariable(name, true));
}

std::string StrideCompiler::findUnknownIndex(
    const std::vector<std::variant<size_t, std::string>> &indices) const {
  for (const auto &index : indices) {
    const auto *name = std::get_if<std::string>(&index);
    if (name && !canReadIndex(*name)) {
      return *name;
    }
  }
  return "";
}

llvm::Value *StrideCompiler::unknownVariable(const std::string &name,
                                             const std::string &location) {
  std::string message = location != "?" ? location : currentStatement;
  if (!message.empty()) {
    message += ": ";
  }
  message += "Unknown variable name: " + name;
  if (!currentModule.empty()) {
    message += ", in module " + currentModule +
               ". A module can't use a signal declared outside it: pass it in "
               "through a port";
  }
  return LogErrorV(message.c_str());
}

StrideCompiler::CheckedIndex StrideCompiler::resolveCheckedIndex(
    const std::vector<std::variant<size_t, std::string>> &indices,
    const llvm::Value *basePtr, uint64_t arraySize,
    const std::string &indexDataType) {
  CheckedIndex result;
  if (indices.empty()) {
    return result;
  }
  llvm::Value *size = arraySize > 0 ? Builder->getInt64(arraySize) : nullptr;
  if (!size) {
    auto known = argumentArraySizes.find(basePtr);
    if (known != argumentArraySizes.end()) {
      size = Builder->CreateZExtOrTrunc(known->second, Builder->getInt64Ty(),
                                        "array_size");
    }
  }
  const auto &idx = indices[0];
  if (const size_t *intIdx = std::get_if<size_t>(&idx)) {
    const int64_t signedConst = static_cast<int64_t>(*intIdx);
    if (signedConst < 0 || (arraySize > 0 && *intIdx >= arraySize)) {
      result.staticallyOutOfBounds = true;
    }
    result.index =
        llvm::ConstantInt::get(*TheContext, llvm::APInt(64, *intIdx));
    if (boundsCheck && size && arraySize == 0) {
      result.inBounds =
          Builder->CreateICmpULT(result.index, size, "idx_in_bounds");
    }
    return result;
  }

  if (const std::string *strIdx = std::get_if<std::string>(&idx)) {
    llvm::Value *indexVal = nullptr;
    auto it = NamedValues.find(*strIdx);
    if (it != NamedValues.end()) {
      indexVal = it->second.first;
      if (indexVal->getType()->isPointerTy()) {
        indexVal = createVarLoad(it->second.second.value(), indexVal, *strIdx,
                                 *strIdx);
      }
    } else if (auto *global = TheModule
                                  ? TheModule->getGlobalVariable(*strIdx, true)
                                  : nullptr) {
      // A constant, e.g. one filled while compiling, is a module global
      indexVal = Builder->CreateLoad(global->getValueType(), global, *strIdx);
    } else {
      // Usually reported already, with its location, by the variable it
      // indexes. Without an index the access would use element 0.
      if (compileErrors == 0) {
        unknownVariable(*strIdx);
      }
      return result;
    }

    if (indexVal->getType()->isFloatingPointTy()) {
      indexVal = Builder->CreateFPToSI(indexVal, Builder->getInt64Ty(),
                                       *strIdx + "_idx");
    } else if (indexVal->getType()->isIntegerTy()) {
      std::string effectiveType = indexDataType;
      if (effectiveType.empty() && m_tree) {
        if (auto decl = ASTQuery::findDeclarationByName(*strIdx, {}, m_tree)) {
          effectiveType = getDataTypeName(decl);
        }
      }
      const DataTypes::Info dtInfo = getDataTypeInfo(effectiveType);
      const bool isUnsigned =
          (dtInfo.isInteger() && !dtInfo.isSigned) ||
          indexVal->getType()->isIntegerTy(1);
      if (isUnsigned) {
        indexVal = Builder->CreateZExtOrTrunc(indexVal, Builder->getInt64Ty(),
                                              *strIdx + "_idx");
      } else {
        indexVal = Builder->CreateSExtOrTrunc(indexVal, Builder->getInt64Ty(),
                                              *strIdx + "_idx");
      }
    }
    result.index = indexVal;
    if (boundsCheck && size && indexVal &&
        indexVal->getType()->isIntegerTy()) {
      result.inBounds =
          Builder->CreateICmpULT(indexVal, size, "idx_in_bounds");
    }
  }
  return result;
}

std::vector<llvm::Value *> StrideCompiler::resolveGepIndices(
    const std::vector<std::variant<size_t, std::string>> &indices,
    const std::string &indexDataType) {
  std::vector<llvm::Value *> idxList;
  auto checked = resolveCheckedIndex(indices, nullptr, 0, indexDataType);
  if (checked.index) {
    idxList.push_back(checked.index);
  }
  return idxList;
}

llvm::Value *StrideCompiler::createCheckedArrayLoad(
    llvm::Type *arrayOrElemType, llvm::Value *basePtr,
    const std::vector<std::variant<size_t, std::string>> &indices,
    const std::string &varName, const std::string &indexDataType) {
  llvm::Type *elemType =
      arrayOrElemType->isArrayTy()
          ? static_cast<llvm::ArrayType *>(arrayOrElemType)->getElementType()
          : arrayOrElemType;
  const uint64_t arraySize =
      arrayOrElemType->isArrayTy()
          ? static_cast<llvm::ArrayType *>(arrayOrElemType)->getNumElements()
          : 0;
  CheckedIndex checked =
      resolveCheckedIndex(indices, basePtr, arraySize, indexDataType);
  if (!checked.index) {
    return createVarLoad(elemType, basePtr, varName, varName);
  }
  if (checked.staticallyOutOfBounds) {
    if (boundsCheck) {
      recordStatus(Builder->getInt8(STRIDE_STATUS_OUT_OF_RANGE));
    }
    return llvm::Constant::getNullValue(elemType);
  }
  if (!checked.inBounds) {
    llvm::Value *elemPtr =
        Builder->CreateGEP(elemType, basePtr, checked.index);
    return createVarLoad(elemType, elemPtr, varName, varName);
  }

  llvm::Function *fn = Builder->GetInsertBlock()->getParent();
  llvm::BasicBlock *okBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_ok", fn);
  llvm::BasicBlock *oobBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_oob", fn);
  llvm::BasicBlock *mergeBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_merge", fn);

  Builder->CreateCondBr(checked.inBounds, okBB, oobBB);

  Builder->SetInsertPoint(okBB);
  llvm::Value *elemPtr =
      Builder->CreateInBoundsGEP(elemType, basePtr, checked.index);
  llvm::Value *loaded = createVarLoad(elemType, elemPtr, varName, varName);
  llvm::BasicBlock *okEndBB = Builder->GetInsertBlock();
  Builder->CreateBr(mergeBB);

  Builder->SetInsertPoint(oobBB);
  recordStatus(Builder->getInt8(STRIDE_STATUS_OUT_OF_RANGE));
  llvm::BasicBlock *oobEndBB = Builder->GetInsertBlock();
  Builder->CreateBr(mergeBB);

  Builder->SetInsertPoint(mergeBB);
  llvm::PHINode *phi = Builder->CreatePHI(elemType, 2, varName + "_elem");
  phi->addIncoming(loaded, okEndBB);
  phi->addIncoming(llvm::Constant::getNullValue(elemType), oobEndBB);
  return phi;
}

void StrideCompiler::createCheckedArrayStore(
    llvm::Type *arrayOrElemType, llvm::Value *basePtr,
    const std::vector<std::variant<size_t, std::string>> &indices,
    llvm::Value *valToStore, const std::string &varName,
    const std::string &indexDataType) {
  llvm::Type *elemType =
      arrayOrElemType->isArrayTy()
          ? static_cast<llvm::ArrayType *>(arrayOrElemType)->getElementType()
          : arrayOrElemType;
  const uint64_t arraySize =
      arrayOrElemType->isArrayTy()
          ? static_cast<llvm::ArrayType *>(arrayOrElemType)->getNumElements()
          : 0;
  CheckedIndex checked =
      resolveCheckedIndex(indices, basePtr, arraySize, indexDataType);
  if (!checked.index) {
    createVarStore(valToStore, basePtr, varName);
    return;
  }
  if (checked.staticallyOutOfBounds) {
    if (boundsCheck) {
      recordStatus(Builder->getInt8(STRIDE_STATUS_OUT_OF_RANGE), varName);
    }
    return;
  }
  if (!checked.inBounds) {
    llvm::Value *elemPtr =
        Builder->CreateGEP(elemType, basePtr, checked.index);
    createVarStore(valToStore, elemPtr, varName);
    return;
  }

  llvm::Function *fn = Builder->GetInsertBlock()->getParent();
  llvm::BasicBlock *okBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_store_ok", fn);
  llvm::BasicBlock *oobBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_store_oob", fn);
  llvm::BasicBlock *mergeBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_store_done", fn);

  Builder->CreateCondBr(checked.inBounds, okBB, oobBB);

  Builder->SetInsertPoint(okBB);
  llvm::Value *elemPtr =
      Builder->CreateInBoundsGEP(elemType, basePtr, checked.index);
  createVarStore(valToStore, elemPtr, varName);
  Builder->CreateBr(mergeBB);

  Builder->SetInsertPoint(oobBB);
  recordStatus(Builder->getInt8(STRIDE_STATUS_OUT_OF_RANGE), varName);
  Builder->CreateBr(mergeBB);

  Builder->SetInsertPoint(mergeBB);
}

llvm::Value *StrideCompiler::createCheckedElementPtr(
    llvm::Type *arrayOrElemType, llvm::Value *basePtr,
    const std::vector<std::variant<size_t, std::string>> &indices,
    const std::string &indexDataType, llvm::Type *&outElemType, bool isWrite,
    const std::string &varName) {
  llvm::Type *elemType =
      arrayOrElemType->isArrayTy()
          ? static_cast<llvm::ArrayType *>(arrayOrElemType)->getElementType()
          : arrayOrElemType;
  outElemType = elemType;
  const uint64_t arraySize =
      arrayOrElemType->isArrayTy()
          ? static_cast<llvm::ArrayType *>(arrayOrElemType)->getNumElements()
          : 0;
  CheckedIndex checked =
      resolveCheckedIndex(indices, basePtr, arraySize, indexDataType);
  if (!checked.index) {
    return basePtr;
  }
  if (checked.staticallyOutOfBounds) {
    llvm::Function *fn = Builder->GetInsertBlock()->getParent();
    llvm::AllocaInst *scratchSlot =
        CreateEntryBlockAlloca(fn, varName + "_oob_scratch", elemType);
    Builder->CreateStore(llvm::Constant::getNullValue(elemType), scratchSlot);
    if (boundsCheck) {
      if (isWrite && !varName.empty()) {
        recordStatus(Builder->getInt8(STRIDE_STATUS_OUT_OF_RANGE), varName);
      } else {
        recordStatus(Builder->getInt8(STRIDE_STATUS_OUT_OF_RANGE));
      }
    }
    return scratchSlot;
  }
  if (!checked.inBounds) {
    return Builder->CreateGEP(elemType, basePtr, checked.index);
  }

  llvm::Function *fn = Builder->GetInsertBlock()->getParent();
  llvm::AllocaInst *scratchSlot =
      CreateEntryBlockAlloca(fn, varName + "_oob_scratch", elemType);
  llvm::BasicBlock *okBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_ptr_ok", fn);
  llvm::BasicBlock *oobBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_ptr_oob", fn);
  llvm::BasicBlock *mergeBB =
      llvm::BasicBlock::Create(*TheContext, "bounds_ptr_merge", fn);

  Builder->CreateCondBr(checked.inBounds, okBB, oobBB);

  Builder->SetInsertPoint(okBB);
  if (isWrite && !varName.empty()) {
    // Clear any stale per-variable write status on the in-bounds path so
    // subsequent accumulating status writes reflect only this access.
    recordStatus(Builder->getInt8(STRIDE_STATUS_OK), varName, false);
  }
  llvm::Value *okPtr =
      Builder->CreateInBoundsGEP(elemType, basePtr, checked.index);
  llvm::BasicBlock *okEndBB = Builder->GetInsertBlock();
  Builder->CreateBr(mergeBB);

  Builder->SetInsertPoint(oobBB);
  Builder->CreateStore(llvm::Constant::getNullValue(elemType), scratchSlot);
  if (isWrite && !varName.empty()) {
    recordStatus(Builder->getInt8(STRIDE_STATUS_OUT_OF_RANGE), varName);
  } else {
    recordStatus(Builder->getInt8(STRIDE_STATUS_OUT_OF_RANGE));
  }
  llvm::BasicBlock *oobEndBB = Builder->GetInsertBlock();
  Builder->CreateBr(mergeBB);

  Builder->SetInsertPoint(mergeBB);
  llvm::PHINode *phi = Builder->CreatePHI(
      llvm::PointerType::get(*TheContext, 0), 2, varName + "_elem_ptr");
  phi->addIncoming(okPtr, okEndBB);
  phi->addIncoming(scratchSlot, oobEndBB);
  return phi;
}

llvm::AllocaInst *
StrideCompiler::CreateEntryBlockAllocaArray(llvm::Function *TheFunction,
                                            llvm::StringRef VarName,
                                            llvm::Type *dataType, size_t size) {
  if (!dataType || dataType->isVoidTy()) {
    dataType = realType();
  }
  llvm::ArrayType *arrayTy = llvm::ArrayType::get(dataType, size);
  llvm::IRBuilder<> TmpB(&TheFunction->getEntryBlock(),
                         TheFunction->getEntryBlock().begin());

  llvm::AllocaInst *arrayPtr = TmpB.CreateAlloca(arrayTy, nullptr, VarName);
  pointerElementTypes[arrayPtr] = dataType;
  return arrayPtr;
}

llvm::AllocaInst *StrideCompiler::CreateEntryBlockAllocaArrayConst(
    llvm::Function *TheFunction, llvm::StringRef VarName, llvm::Type *dataType,
    size_t size) {
  if (!dataType || dataType->isVoidTy()) {
    dataType = realType();
  }
  llvm::ArrayType *arrayTy = llvm::ArrayType::get(dataType, size);
  llvm::IRBuilder<> TmpB(&TheFunction->getEntryBlock(),
                         TheFunction->getEntryBlock().begin());

  llvm::AllocaInst *arrayPtr = TmpB.CreateAlloca(arrayTy, nullptr, VarName);
  pointerElementTypes[arrayPtr] = dataType;
  return arrayPtr;
}

void StrideCompiler::createGlobal(std::shared_ptr<DeclarationNode> globalDecl) {
  auto namePrefix = getName();
  std::string fullName;
  if (namePrefix.size() > 0) {
    fullName = getName() + "_";
  }
  fullName += globalDecl->getName();
  llvm::Type *Type = getLLVMType(globalDecl);
  if (globalDecl->getNodeType() == AST::ArrayDeclaration ||
      globalDecl->getEntityType() == "buffer") {
    int size = 0;
    if (globalDecl->getEntityType() == "buffer") {
      // getLLVMType already sized the storage
      size = Type->isArrayTy() ? static_cast<int>(Type->getArrayNumElements())
                               : 0;
    } else {
      // The tree, for sizes that name other declarations (2 * Board.size)
      ScopeStack evalScope;
      if (!connectionScopes.empty() && connectionScopes.back().scope) {
        evalScope = *connectionScopes.back().scope;
      }
      if (auto parent = globalDecl->getCompilerProperty("parent")) {
        if (parent->getNodeType() == AST::Declaration) {
          auto pDecl = std::static_pointer_cast<DeclarationNode>(parent);
          if (auto ents = pDecl->getPropertyValue("entities")) {
            evalScope.push_back({pDecl, ents->getChildren()});
          }
        }
      }
      size = ASTQuery::getEntityDeclaredSize(globalDecl, evalScope, m_tree);
    }
    if (size > 0) {
      if (!Type->isArrayTy()) {
        Type = llvm::ArrayType::get(Type, size);
      }
    } else {
      LOG_ERROR() << "global " << globalDecl->getName()
                  << ": its size is not known when compiling" << std::endl;
      return;
    }
  }
  llvm::Constant *Initializer = nullptr;
  // `value` as written: the one the schema fills in must not hide `default`
  ASTNode valProp;
  for (const auto &property : globalDecl->getProperties()) {
    if (property->getName() == "value" &&
        !property->getCompilerProperty("defaultFilled")) {
      valProp = property->getValue();
    }
  }
  if (!valProp) {
    valProp = globalDecl->getPropertyValue("default");
  }
  if (!valProp) {
    valProp = globalDecl->getPropertyValue("value");
  }
  if (!Initializer && Type->isArrayTy()) {
    Initializer = llvm::ConstantAggregateZero::get(Type);
  }
  if (valProp) {
    if (Type->isArrayTy() && (valProp->getNodeType() == AST::Int ||
                              valProp->getNodeType() == AST::Real ||
                              valProp->getNodeType() == AST::Switch)) {
      // One value for every element
      if (auto *filled = makeDefaultConstant(valProp, Type)) {
        Initializer = filled;
      }
    } else if (valProp->getNodeType() == AST::Int) {
      int64_t v = std::static_pointer_cast<ValueNode>(valProp)->getIntValue();
      if (Type->isIntegerTy(32)) {
        Initializer = llvm::ConstantInt::get(Type, static_cast<int32_t>(v));
      } else if (Type->isIntegerTy()) {
        Initializer = llvm::ConstantInt::get(Type, v);
      } else if (Type->isFloatingPointTy()) {
        Initializer = llvm::ConstantFP::get(Type, static_cast<double>(v));
      }
    } else if (valProp->getNodeType() == AST::Real) {
      double v = std::static_pointer_cast<ValueNode>(valProp)->getRealValue();
      if (Type->isFloatingPointTy()) {
        Initializer = llvm::ConstantFP::get(Type, v);
      } else if (Type->isIntegerTy()) {
        Initializer = llvm::ConstantInt::get(Type, static_cast<int64_t>(v));
      }
    } else if (valProp->getNodeType() == AST::Switch) {
      bool v = std::static_pointer_cast<ValueNode>(valProp)->getSwitchValue();
      Initializer = llvm::ConstantInt::get(Type, v ? 1 : 0);
    } else if (valProp->getNodeType() == AST::String && Type->isStructTy()) {
      std::string s =
          std::static_pointer_cast<ValueNode>(valProp)->getStringValue();
      auto *strConst = llvm::ConstantDataArray::getString(*TheContext, s, true);
      auto *strGlobal = new llvm::GlobalVariable(
          *TheModule, strConst->getType(), true,
          llvm::GlobalValue::PrivateLinkage, strConst, ".str.const");
      llvm::Constant *zero =
          llvm::ConstantInt::get(llvm::Type::getInt32Ty(*TheContext), 0);
      llvm::Constant *indices[] = {zero, zero};
      llvm::Constant *ptrConst = llvm::ConstantExpr::getInBoundsGetElementPtr(
          strConst->getType(), strGlobal, indices);
      llvm::Constant *lenConst = llvm::ConstantInt::get(
          llvm::Type::getInt32Ty(*TheContext), static_cast<int32_t>(s.size()));
      Initializer = llvm::ConstantStruct::get(
          llvm::cast<llvm::StructType>(Type), {ptrConst, lenConst});
    } else if (valProp->getNodeType() == AST::List && Type->isArrayTy()) {
      Initializer = makeDefaultConstant(valProp, Type);
      if (!Initializer) {
        LOG_ERROR() << "Initial values of '" << globalDecl->getName()
                    << "' do not match its size of "
                    << Type->getArrayNumElements() << std::endl;
      }
    }
  }
  if (!Initializer) {
    Initializer = llvm::Constant::getNullValue(Type);
  }

  // A constant is read-only data, private to the module. Lookups with a
  // constant index are folded, and LLVM removes the global when nothing reads
  // it at run time. A constant without a value is written once at run time
  // (a table filled at setup), so it stays private but writable.
  bool isConstant = ASTQuery::isConstant(globalDecl, {}, m_tree);
  auto constantValue = globalDecl->getPropertyValue("value");
  bool isReadOnly = isConstant && constantValue &&
                    constantValue->getNodeType() != AST::None;
  llvm::GlobalVariable *MyGlobal = new llvm::GlobalVariable(
      *TheModule, Type, isReadOnly,
      // External linkage makes signals visible to the JIT
      isConstant ? llvm::GlobalValue::InternalLinkage
                 : llvm::GlobalValue::ExternalLinkage,
      Initializer, fullName);

  // Avoid optimization to force memory location
  MyGlobal->setUnnamedAddr(isReadOnly ? llvm::GlobalValue::UnnamedAddr::Global
                                      : llvm::GlobalValue::UnnamedAddr::None);
  // Optional: Set data alignment for optimal CPU access
  MyGlobal->setAlignment(llvm::MaybeAlign(4));
  LOG_DEBUG() << "global " << fullName << (isReadOnly ? " (constant)" : "")
              << std::endl;

  m_globals[globalDecl->getName()] = {MyGlobal, Type};

  // The characters of a String signal (see commitStringWrite)
  if (!isConstant) {
    if (llvm::Type *charsType = stringCharsType(globalDecl, Type)) {
      auto *chars = new llvm::GlobalVariable(
          *TheModule, charsType, false, llvm::GlobalValue::ExternalLinkage,
          llvm::Constant::getNullValue(charsType),
          stringCharsName(fullName));
      m_globals[stringCharsName(globalDecl->getName())] = {chars, charsType};
      llvm::Type *statusType = llvm::Type::getInt8Ty(*TheContext);
      auto *status = new llvm::GlobalVariable(
          *TheModule, statusType, false, llvm::GlobalValue::ExternalLinkage,
          llvm::Constant::getNullValue(statusType),
          statusName(fullName));
      m_globals[statusName(globalDecl->getName())] = {status, statusType};
    }
  }
}

void StrideCompiler::recordStatus(llvm::Value *status) {
  if (!status || !statusPtr) {
    return;
  }
  llvm::Type *i8Ty = llvm::Type::getInt8Ty(*TheContext);
  if (status->getType() != i8Ty) {
    status = Builder->CreateIntCast(status, i8Ty, false, "status");
  }
  llvm::Value *word = Builder->CreateLoad(i8Ty, statusPtr, "domain_status");
  Builder->CreateStore(Builder->CreateOr(word, status), statusPtr);

  // Debug builds: log a failure with the location of the statement that
  // made it (inside a module: the location of the module's call)
  if (statusLogPtr && statusCountPtr) {
    llvm::Function *function = Builder->GetInsertBlock()->getParent();
    llvm::BasicBlock *logBB =
        llvm::BasicBlock::Create(*TheContext, "status_log", function);
    llvm::BasicBlock *contBB =
        llvm::BasicBlock::Create(*TheContext, "status_logged", function);
    Builder->CreateCondBr(
        Builder->CreateICmpNE(status, llvm::ConstantInt::get(i8Ty, 0)), logBB,
        contBB);
    Builder->SetInsertPoint(logBB);
    unsigned line = 0;
    unsigned column = 0;
    if (const llvm::DebugLoc &location = Builder->getCurrentDebugLocation()) {
      line = location.getLine();
      column = location.getCol();
    }
    llvm::Type *i32Ty = llvm::Type::getInt32Ty(*TheContext);
    llvm::StructType *entryType = statusLogEntryType();
    llvm::Type *logType = llvm::ArrayType::get(entryType, kStatusLogSize);
    llvm::Value *count = Builder->CreateLoad(i32Ty, statusCountPtr, "count");
    llvm::Value *slot =
        Builder->CreateURem(count, Builder->getInt32(kStatusLogSize));
    llvm::Value *entry = Builder->CreateInBoundsGEP(
        logType, statusLogPtr, {Builder->getInt32(0), slot}, "log_entry");
    Builder->CreateStore(Builder->getInt32(line),
                         Builder->CreateStructGEP(entryType, entry, 0));
    Builder->CreateStore(Builder->getInt16(static_cast<uint16_t>(column)),
                         Builder->CreateStructGEP(entryType, entry, 1));
    Builder->CreateStore(status, Builder->CreateStructGEP(entryType, entry, 2));
    Builder->CreateStore(Builder->CreateAdd(count, Builder->getInt32(1)),
                         statusCountPtr);
    Builder->CreateBr(contBB);
    Builder->SetInsertPoint(contBB);
  }
}

llvm::StructType *StrideCompiler::statusLogEntryType() {
  return llvm::StructType::get(*TheContext,
                               {llvm::Type::getInt32Ty(*TheContext),
                                llvm::Type::getInt16Ty(*TheContext),
                                llvm::Type::getInt8Ty(*TheContext)});
}

void StrideCompiler::recordStatus(llvm::Value *status,
                                  const std::string &varName,
                                  bool accumulate) {
  recordStatus(status);
  if (!status) {
    return;
  }
  const std::string name = statusName(varName);
  llvm::Value *slot = nullptr;
  auto it = NamedValues.find(name);
  if (it != NamedValues.end()) {
    slot = it->second.first;
  } else if (globalExists(name)) {
    slot = getGlobal(name).first;
  }
  if (slot && slot->getType()->isPointerTy()) {
    llvm::Type *i8Ty = llvm::Type::getInt8Ty(*TheContext);
    if (status->getType() != i8Ty) {
      status = Builder->CreateIntCast(status, i8Ty, false, "status");
    }
    if (accumulate) {
      llvm::Value *previous = Builder->CreateLoad(i8Ty, slot, "write_status");
      status = Builder->CreateOr(previous, status);
    }
    Builder->CreateStore(status, slot);
  }
}

std::optional<uint64_t>
StrideCompiler::stringCapacity(const std::string &name) {
  const std::string charsName = stringCharsName(name);
  std::optional<llvm::Type *> type;
  auto it = NamedValues.find(charsName);
  if (it != NamedValues.end()) {
    type = it->second.second;
  } else if (globalExists(charsName)) {
    type = getGlobal(charsName).second;
  }
  if (!type || !*type || !(*type)->isArrayTy()) {
    return std::nullopt;
  }
  llvm::Type *chars = *type;
  if (chars->getArrayElementType()->isArrayTy()) {
    chars = chars->getArrayElementType();
  }
  return chars->getArrayNumElements();
}

bool StrideCompiler::isAvrTarget() const {
  if (!TheModule) {
    return false;
  }
#if LLVM_VERSION_MAJOR >= 20
  const std::string triple = TheModule->getTargetTriple().str();
#else
  const std::string triple = TheModule->getTargetTriple();
#endif
  return triple.rfind("avr", 0) == 0;
}

llvm::LoadInst *StrideCompiler::createVarLoad(llvm::Type *ty, llvm::Value *ptr,
                                              const std::string &varName,
                                              const std::string &instName) {
  if (!isIsrSharedVariable(varName)) {
    return Builder->CreateLoad(ty, ptr, instName);
  }
  bool needGuard = !isCurrentDomainInterrupt && isAvrTarget() && ty &&
                   ty->getPrimitiveSizeInBits() > 8;
  if (!needGuard) {
    return Builder->CreateLoad(ty, ptr, /*isVolatile=*/true, instName);
  }
  llvm::Type *i8Ty = llvm::Type::getInt8Ty(*TheContext);
  llvm::Type *intPtrTy = TheModule->getDataLayout().getIntPtrType(*TheContext);
  llvm::Value *sregPtr = Builder->CreateIntToPtr(
      llvm::ConstantInt::get(intPtrTy, 0x5F),
      llvm::PointerType::get(*TheContext, 0), "sreg_ptr");
  llvm::Value *savedSreg =
      Builder->CreateLoad(i8Ty, sregPtr, /*isVolatile=*/true, "sreg");
  auto *voidFnTy =
      llvm::FunctionType::get(llvm::Type::getVoidTy(*TheContext), false);
  Builder->CreateCall(
      llvm::InlineAsm::get(voidFnTy, "cli", "~{memory}", /*hasSideEffects=*/true));
  llvm::LoadInst *load =
      Builder->CreateLoad(ty, ptr, /*isVolatile=*/true, instName);
  Builder->CreateStore(savedSreg, sregPtr, /*isVolatile=*/true);
  return load;
}

llvm::StoreInst *StrideCompiler::createVarStore(llvm::Value *val,
                                                llvm::Value *ptr,
                                                const std::string &varName) {
  if (!isIsrSharedVariable(varName)) {
    return Builder->CreateStore(val, ptr);
  }
  llvm::Type *ty = val ? val->getType() : nullptr;
  bool needGuard = !isCurrentDomainInterrupt && isAvrTarget() && ty &&
                   ty->getPrimitiveSizeInBits() > 8;
  if (!needGuard) {
    return Builder->CreateStore(val, ptr, /*isVolatile=*/true);
  }
  llvm::Type *i8Ty = llvm::Type::getInt8Ty(*TheContext);
  llvm::Type *intPtrTy = TheModule->getDataLayout().getIntPtrType(*TheContext);
  llvm::Value *sregPtr = Builder->CreateIntToPtr(
      llvm::ConstantInt::get(intPtrTy, 0x5F),
      llvm::PointerType::get(*TheContext, 0), "sreg_ptr");
  llvm::Value *savedSreg =
      Builder->CreateLoad(i8Ty, sregPtr, /*isVolatile=*/true, "sreg");
  auto *voidFnTy =
      llvm::FunctionType::get(llvm::Type::getVoidTy(*TheContext), false);
  Builder->CreateCall(
      llvm::InlineAsm::get(voidFnTy, "cli", "~{memory}", /*hasSideEffects=*/true));
  llvm::StoreInst *store =
      Builder->CreateStore(val, ptr, /*isVolatile=*/true);
  Builder->CreateStore(savedSreg, sregPtr, /*isVolatile=*/true);
  return store;
}

llvm::Value *StrideCompiler::takeScratch(uint64_t bytes) {
  llvm::Type *i8Ty = llvm::Type::getInt8Ty(*TheContext);
  if (!scratch.alloca) {
    // Sized by finishScratch once the whole body is known
    llvm::Function *function = Builder->GetInsertBlock()->getParent();
    scratch.alloca = CreateEntryBlockAlloca(function, "string_scratch",
                                            llvm::ArrayType::get(i8Ty, 1));
  }
  llvm::Value *ptr = Builder->CreateInBoundsGEP(
      i8Ty, scratch.alloca, Builder->getInt64(scratch.offset), "scratch");
  scratch.offset += bytes;
  scratch.size = std::max(scratch.size, scratch.offset);
  return ptr;
}

void StrideCompiler::finishScratch() {
  if (scratch.alloca) {
    scratch.alloca->setAllocatedType(llvm::ArrayType::get(
        llvm::Type::getInt8Ty(*TheContext), std::max<uint64_t>(scratch.size, 1)));
  }
}

bool StrideCompiler::isStringType(llvm::Type *type) {
  auto it = typesMap.find(DataTypes::String);
  return type && it != typesMap.end() && type == it->second;
}

int StrideCompiler::stringMaxSize(std::shared_ptr<DeclarationNode> decl) {
  if (decl) {
    auto maxSize = decl->getPropertyValue("maxSize");
    if (maxSize && maxSize->getNodeType() == AST::Int) {
      int64_t value =
          std::static_pointer_cast<ValueNode>(maxSize)->getIntValue();
      if (value > 0 && value <= INT32_MAX) {
        return static_cast<int>(value);
      }
    }
  }
  return kDefaultStringMaxSize;
}

llvm::Type *
StrideCompiler::stringCharsType(std::shared_ptr<DeclarationNode> decl,
                                llvm::Type *varType) {
  if (!varType) {
    return nullptr;
  }
  auto *charsType = llvm::ArrayType::get(llvm::Type::getInt8Ty(*TheContext),
                                         stringMaxSize(decl));
  if (isStringType(varType)) {
    return charsType;
  }
  if (varType->isArrayTy() && isStringType(varType->getArrayElementType())) {
    return llvm::ArrayType::get(charsType, varType->getArrayNumElements());
  }
  return nullptr;
}

void StrideCompiler::commitStringWrite(
    const std::string &name,
    const std::vector<std::variant<size_t, std::string>> &indices,
    bool freshWrite, bool reportStatus, const std::string &indexDataType) {
  // The variable and its companion, as locals (state fields) or globals
  std::pair<llvm::Value *, std::optional<llvm::Type *>> var{nullptr, {}};
  std::pair<llvm::Value *, std::optional<llvm::Type *>> chars{nullptr, {}};
  const std::string charsName = stringCharsName(name);
  auto charsIt = NamedValues.find(charsName);
  if (charsIt != NamedValues.end()) {
    chars = charsIt->second;
    auto varIt = NamedValues.find(name);
    if (varIt != NamedValues.end()) {
      var = varIt->second;
    }
  } else if (globalExists(charsName) && globalExists(name)) {
    chars = getGlobal(charsName);
    var = getGlobal(name);
  }
  if (!var.first || !chars.first || !var.second || !chars.second ||
      !var.first->getType()->isPointerTy() ||
      !chars.first->getType()->isPointerTy()) {
    return;
  }
  llvm::Type *varType = *var.second;
  llvm::Type *charsType = *chars.second;

  llvm::Type *i32Ty = llvm::Type::getInt32Ty(*TheContext);
  llvm::Value *zero = Builder->getInt32(0);

  auto emitStoreCall = [&](llvm::Value *slot, llvm::Value *buffer,
                           uint64_t capacity) {
    llvm::Function *store = TheModule->getFunction("__stride_rt_string_store");
    if (!store) {
      llvm::Type *ptrTy = llvm::PointerType::get(*TheContext, 0);
      store = llvm::Function::Create(
          llvm::FunctionType::get(llvm::Type::getInt8Ty(*TheContext),
                                  {ptrTy, ptrTy, i32Ty}, false),
          llvm::Function::ExternalLinkage, "__stride_rt_string_store",
          *TheModule);
    }
    llvm::Value *status = Builder->CreateCall(
        store,
        {slot, buffer, Builder->getInt32(static_cast<uint32_t>(capacity))},
        "store_status");
    if (reportStatus) {
      recordStatus(status, name, /* accumulate */ !freshWrite);
    }
  };

  if (indices.empty()) {
    if (!isStringType(varType) || !charsType->isArrayTy()) {
      return; // a whole array written at once is not a string write
    }
    uint64_t capacity = charsType->getArrayNumElements();
    llvm::Value *buffer = Builder->CreateInBoundsGEP(
        charsType, chars.first, {zero, zero}, name + "_chars");
    emitStoreCall(var.first, buffer, capacity);
    return;
  }

  if (!varType->isArrayTy() || !charsType->isArrayTy() ||
      !charsType->getArrayElementType()->isArrayTy()) {
    return;
  }
  const uint64_t arraySize = varType->getArrayNumElements();
  CheckedIndex checked =
      resolveCheckedIndex(indices, var.first, arraySize, indexDataType);
  if (!checked.index || !checked.index->getType()->isIntegerTy() ||
      checked.staticallyOutOfBounds) {
    return;
  }

  auto emitIndexedCommit = [&]() {
    llvm::Type *elemType = varType->getArrayElementType();
    llvm::Value *slot =
        Builder->CreateGEP(elemType, var.first, checked.index, name + "_slot");
    llvm::Type *elemChars = charsType->getArrayElementType();
    uint64_t capacity = elemChars->getArrayNumElements();
    llvm::Value *buffer = Builder->CreateInBoundsGEP(
        charsType, chars.first,
        {Builder->getInt64(0), checked.index, Builder->getInt64(0)},
        name + "_chars");
    emitStoreCall(slot, buffer, capacity);
  };

  if (!checked.inBounds) {
    emitIndexedCommit();
    return;
  }

  // The preceding write already recorded STRIDE_STATUS_OUT_OF_RANGE when out
  // of bounds; skip __stride_rt_string_store without touching companion chars.
  llvm::Function *fn = Builder->GetInsertBlock()->getParent();
  llvm::BasicBlock *okBB =
      llvm::BasicBlock::Create(*TheContext, "str_commit_ok", fn);
  llvm::BasicBlock *doneBB =
      llvm::BasicBlock::Create(*TheContext, "str_commit_done", fn);
  Builder->CreateCondBr(checked.inBounds, okBB, doneBB);

  Builder->SetInsertPoint(okBB);
  emitIndexedCommit();
  Builder->CreateBr(doneBB);

  Builder->SetInsertPoint(doneBB);
}

llvm::Type *StrideCompiler::getElementType(llvm::Value *V) {
  if (!V)
    return nullptr;
  if (auto *alloca = llvm::dyn_cast<llvm::AllocaInst>(V)) {
    return alloca->getAllocatedType();
  }
  if (auto *global = llvm::dyn_cast<llvm::GlobalVariable>(V)) {
    return global->getValueType();
  }
  if (auto *arg = llvm::dyn_cast<llvm::Argument>(V)) {
    if (auto *PF = arg->getParent()) {
      return PF->getFunctionType()->getParamType(arg->getArgNo());
      // Wait, for pointers, we might need the pointee type.
      // But arguments are often pointers to types.
    }
  }
  auto it = pointerElementTypes.find(V);
  if (it != pointerElementTypes.end()) {
    return it->second;
  }
#if LLVM_VERSION_MAJOR < 17
  if (V->getType()->isPointerTy()) {
    // This will emit a warning but work in older LLVMs
    return V->getType()->getPointerElementType();
  }
#endif
  return nullptr;
}

void StrideCompiler::setConfiguration(StrideConfig option, bool enable) {
  if (enable) {
    m_configuration |= option;
  } else {
    m_configuration &= (UINT64_MAX & ~option);
  }
}

bool StrideCompiler::hasConfiguration(StrideConfig option) {
  return (m_configuration & option) == option;
}

llvm::Type *
StrideCompiler::getLLVMType(std::shared_ptr<strd::DeclarationNode> decl,
                            const ScopeStack &scope) {
  if (!decl) {
    return typesMap[""];
  }
  if (decl->getEntityType() == "switch" || decl->getEntityType() == "trigger") {
    return typesMap[DataTypes::Switch];
  }
  if (decl->getEntityType() == "string") {
    return typesMap[DataTypes::String];
  }
  if (decl->getEntityType() == "constant") {
    if (auto valProp = decl->getPropertyValue("value")) {
      if (valProp->getNodeType() == strd::AST::String) {
        return typesMap[DataTypes::String];
      } else if (valProp->getNodeType() == strd::AST::Int ||
                 valProp->getNodeType() == strd::AST::Real) {
        return typesMap[DataTypes::literalType(
            *std::static_pointer_cast<strd::ValueNode>(valProp))];
      } else if (valProp->getNodeType() == strd::AST::Switch) {
        return typesMap[DataTypes::Switch];
      } else if (valProp->getNodeType() == strd::AST::List) {
        // A constant array takes the type of its values
        auto listType =
            CodeAnalysis::getDataTypeForDeclaration(decl, {}, m_tree);
        if (typesMap.find(listType) != typesMap.end() &&
            !typesMap[listType]->isVoidTy()) {
          return typesMap[listType];
        }
      }
    }
  }
  auto typePropNode = decl->getPropertyValue("type");
  std::string type = DataTypes::Real;
  if (typePropNode) {
    if (typePropNode->getNodeType() == strd::AST::Entity) {
      type =
          std::static_pointer_cast<strd::EntityNode>(typePropNode)->getName();
    } else if (typePropNode->getNodeType() == strd::AST::MemberAccess) {
      type = DataTypes::Real;
    } else {
      LOG_DEBUG() << decl->getName() << ": type " << typePropNode->toText()
                  << " is not a type name; using " << type << std::endl;
    }
  }
  if (decl->getEntityType() == "reaction") {
    return typesMap[DataTypes::Switch];
  }
  if (decl->getEntityType() == "iterator") {
    auto entityProp = decl->getPropertyValue("entity");
    if (entityProp && entityProp->getNodeType() != strd::AST::None) {
      auto targetDecl = findConnectedDeclaration(entityProp);
      if (!targetDecl && m_tree) {
        targetDecl = ASTQuery::findDeclarationForNode(entityProp, {}, m_tree);
      }
      if (targetDecl) {
        if (targetDecl->getEntityType() == "buffer") {
          auto tProp = targetDecl->getPropertyValue("type");
          std::string tName =
              (tProp && tProp->getNodeType() == strd::AST::Entity)
                  ? ASTQuery::getNodeName(tProp)
                  : DataTypes::Real;
          return (!tName.empty() && typesMap.find(tName) != typesMap.end() &&
                  !typesMap[tName]->isVoidTy())
                     ? typesMap[tName]
                     : typesMap[DataTypes::Real];
        }
        return getLLVMType(targetDecl);
      }
    }
    auto startProp = decl->getPropertyValue("default");
    auto incProp = decl->getPropertyValue("increment");
    auto limitProp = decl->getPropertyValue("limit");
    if ((startProp && startProp->getNodeType() == strd::AST::Real) ||
        (incProp && incProp->getNodeType() == strd::AST::Real) ||
        (limitProp && limitProp->getNodeType() == strd::AST::Real)) {
      return typesMap[DataTypes::Real];
    }
    return typesMap[DataTypes::Int];
  }
  if (decl->getEntityType() == "sequence") {
    auto fromProp = decl->getPropertyValue("from");
    auto defProp = decl->getPropertyValue("default");
    auto stepProp = decl->getPropertyValue("step");
    auto incProp = decl->getPropertyValue("increment");
    auto limitProp = decl->getPropertyValue("limit");
    if ((fromProp && fromProp->getNodeType() == strd::AST::Real) ||
        (defProp && defProp->getNodeType() == strd::AST::Real) ||
        (stepProp && stepProp->getNodeType() == strd::AST::Real) ||
        (incProp && incProp->getNodeType() == strd::AST::Real) ||
        (limitProp && limitProp->getNodeType() == strd::AST::Real)) {
      return typesMap[DataTypes::Real];
    }
    return typesMap[DataTypes::Int];
  }
  if (decl->getEntityType() == "buffer") {
    auto spec = BufferSpec::fromDeclaration(decl, m_tree);
    llvm::Type *elemTy = (!type.empty() && typesMap.find(type) != typesMap.end() &&
                          !typesMap[type]->isVoidTy())
                             ? typesMap[type]
                             : typesMap[DataTypes::Real];
    if (spec.valid()) {
      return llvm::ArrayType::get(elemTy, spec.storageSize());
    }
    return elemTy;
  }
  if (!type.empty() && typesMap.find(type) != typesMap.end() &&
      !typesMap[type]->isVoidTy()) {
    return typesMap[type];
  }
  return typesMap[DataTypes::Real];
}

llvm::Type *StrideCompiler::getLLVMTypeForCodegenEntity(
    std::shared_ptr<DeclarationNode> decl,
    std::shared_ptr<DeclarationNode> funcDecl,
    std::shared_ptr<FunctionNode> functionInstance) {
  if (!decl) {
    return typesMap[""];
  }
  if (decl->getEntityType() == "switch" || decl->getEntityType() == "trigger") {
    return typesMap[DataTypes::Switch];
  }
  if (decl->getEntityType() == "string") {
    return typesMap[DataTypes::String];
  }
  if (decl->getEntityType() == "constant" ||
      decl->getEntityType() == "sequence") {
    return getLLVMType(decl);
  }
  if (decl->getEntityType() == "iterator") {
    auto entityProp = decl->getPropertyValue("entity");
    if (entityProp && entityProp->getNodeType() != strd::AST::None) {
      auto targetDecl = findConnectedDeclaration(entityProp);
      if (!targetDecl && funcDecl) {
        if (auto entities = funcDecl->getPropertyValue("entities")) {
          targetDecl = ASTQuery::findDeclarationForNode(
              entityProp, {{funcDecl, entities->getChildren()}}, m_tree);
        }
      }
      if (!targetDecl && m_tree) {
        targetDecl = ASTQuery::findDeclarationForNode(entityProp, {}, m_tree);
      }
      if (targetDecl) {
        if (targetDecl->getEntityType() == "buffer") {
          return getLLVMType(decl);
        }
        return getLLVMTypeForCodegenEntity(targetDecl, funcDecl,
                                           functionInstance);
      }
    }
    return getLLVMType(decl);
  }
  auto typePropNode = decl->getPropertyValue("type");
  std::string type = DataTypes::Real;
  if (typePropNode) {
    if (typePropNode->getNodeType() == strd::AST::Entity) {
      type =
          std::static_pointer_cast<strd::EntityNode>(typePropNode)->getName();
    } else if (typePropNode->getNodeType() == strd::AST::MemberAccess) {
      auto typeProp =
          std::static_pointer_cast<strd::MemberAccessNode>(typePropNode);
      if (typeProp->getPropertyName() != "type") {
        LOG_ERROR() << "ERROR invalid port for type for " << decl->toText()
                    << std::endl;
        return typesMap[type];
      }
      if (llvm::Type *resolved =
              resolvePortMemberType(typeProp, funcDecl, functionInstance, 0)) {
        return resolved;
      }
    } else {
      LOG_DEBUG() << decl->getName() << ": type " << typePropNode->toText()
                  << " is not a type name; using " << type << std::endl;
    }
  }
  if (decl->getEntityType() == "reaction") {
    return typesMap[DataTypes::Switch];
  }
  if (!type.empty() && typesMap.find(type) != typesMap.end() &&
      !typesMap[type]->isVoidTy()) {
    return typesMap[type];
  }
  return typesMap[DataTypes::Real];
}

// Port types can chain through several functions (a >> Abs() >> Abs() >> b).
// Bounds the recursion if declarations are cyclic.
static constexpr int kMaxPortTypeDepth = 32;

llvm::Type *StrideCompiler::resolvePortMemberType(
    std::shared_ptr<MemberAccessNode> typeProp,
    std::shared_ptr<DeclarationNode> funcDecl,
    std::shared_ptr<FunctionNode> instance, int depth) {
  if (!typeProp || !funcDecl || !instance || depth > kMaxPortTypeDepth) {
    return nullptr;
  }
  auto outputPort = ASTQuery::getModuleMainOutputPort(funcDecl);
  if (outputPort && outputPort->getName() == typeProp->getEntity()) {
    return getConnectedNodeType(instance->getCompilerProperty("outputEntity"),
                                true, depth + 1);
  }
  auto inputPort = ASTQuery::getModuleMainInputPort(funcDecl);
  if (inputPort && inputPort->getName() == typeProp->getEntity()) {
    return getConnectedNodeType(instance->getCompilerProperty("inputEntity"),
                                false, depth + 1);
  }
  return nullptr;
}

llvm::Type *
StrideCompiler::getPortEntityType(std::shared_ptr<DeclarationNode> portDecl,
                                 std::shared_ptr<DeclarationNode> funcDecl,
                                 std::shared_ptr<FunctionNode> instance,
                                 int depth) {
  if (!portDecl || !funcDecl || depth > kMaxPortTypeDepth) {
    return nullptr;
  }
  auto blocks = funcDecl->getPropertyValue("entities");
  if (!blocks) {
    return nullptr;
  }
  std::string blockName = ASTQuery::getNodeName(portDecl->getPropertyValue("entity"));
  for (const auto &node : blocks->getChildren()) {
    if (node->getNodeType() != AST::Declaration &&
        node->getNodeType() != AST::ArrayDeclaration) {
      continue;
    }
    auto blockDecl = std::static_pointer_cast<DeclarationNode>(node);
    if (blockDecl->getName() != blockName) {
      continue;
    }
    auto typeProp = blockDecl->getPropertyValue("type");
    if (typeProp && typeProp->getNodeType() == AST::MemberAccess) {
      return resolvePortMemberType(
          std::static_pointer_cast<MemberAccessNode>(typeProp), funcDecl,
          instance, depth + 1);
    }
    return getLLVMType(blockDecl);
  }
  return nullptr;
}

std::shared_ptr<DeclarationNode>
StrideCompiler::findConnectedDeclaration(ASTNode node) const {
  auto decl = std::static_pointer_cast<DeclarationNode>(
      node->getCompilerProperty("declaration"));
  // The resolver does not attach declarations to every stream node (e.g. in a
  // state's updateGuard), so look them up in the instance's scope.
  if (!decl && !connectionScopes.empty()) {
    const auto &context = connectionScopes.back();
    if (context.scope) {
      decl = ASTQuery::findDeclarationForNode(node, *context.scope, context.tree);
    }
  }
  if (decl && decl->getEntityType() == "platformModule") {
    return nullptr;
  }
  return decl;
}

llvm::Type *StrideCompiler::getConnectedNodeType(ASTNode node,
                                                 bool isDownstream, int depth) {
  if (!node || depth > kMaxPortTypeDepth) {
    return nullptr;
  }
  switch (node->getNodeType()) {
  case AST::Int:
  case AST::Real:
    return typesMap[DataTypes::literalType(
        *std::static_pointer_cast<ValueNode>(node))];
  case AST::Switch:
    return typesMap[DataTypes::Switch];
  case AST::String:
    return typesMap[DataTypes::String];
  case AST::Entity:
  case AST::Array: {
    auto decl = findConnectedDeclaration(node);
    return decl ? getLLVMType(decl) : nullptr;
  }
  case AST::Function: {
    auto decl = findConnectedDeclaration(node);
    if (!decl) {
      return nullptr;
    }
    auto port = isDownstream ? ASTQuery::getModuleMainInputPort(decl)
                             : ASTQuery::getModuleMainOutputPort(decl);
    return getPortEntityType(port, decl,
                            std::static_pointer_cast<FunctionNode>(node),
                            depth + 1);
  }
  case AST::List: {
    // Elements of a list feed one array, so a real element makes it real.
    llvm::Type *result = nullptr;
    for (const auto &child : node->getChildren()) {
      llvm::Type *elemType = getConnectedNodeType(child, isDownstream, depth + 1);
      if (!elemType) {
        return nullptr;
      }
      if (!result || elemType->isFloatingPointTy()) {
        result = elemType;
      }
    }
    return result;
  }
  default:
    return nullptr;
  }
}

void StrideCompiler::pushName(std::string name) {
  char buf[4]; // 3 chars + 1 null terminator
  std::snprintf(buf, sizeof(buf), "%03d", m_idCounter++);
  m_nameStack.push_back(name + "_" + std::string(buf));
}

void StrideCompiler::popName() { m_nameStack.pop_back(); }

std::string StrideCompiler::getName() {
  std::string result = "";
  for (const auto &name : m_nameStack) {
    result += name + "_";
  }
  if (result.size() > 0) {
    result.pop_back();
  }
  return result;
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
strd::StrideCompiler::getGlobal(std::string globalName) {
  if (globalExists(globalName)) {
    auto global = m_globals[globalName];
    return global;
  }
  return {nullptr, std::nullopt};
}

bool StrideCompiler::globalExists(std::string globalName) {
  return m_globals.find(globalName) != m_globals.end();
}

const std::vector<StrideCompiler::DynamicDomainField> *
StrideCompiler::findDynamicDomainFields(ASTNode domainDecl) const {
  if (!domainDecl) {
    return nullptr;
  }
  auto it = dynamicDomainFields.find(domainDecl);
  if (it != dynamicDomainFields.end()) {
    return &it->second;
  }
  // Fallback by name (instance pointers can differ between tree passes)
  std::string name = ASTQuery::getNodeName(domainDecl);
  for (const auto &pair : dynamicDomainFields) {
    if (pair.first && ASTQuery::getNodeName(pair.first) == name) {
      return &pair.second;
    }
  }
  return nullptr;
}

bool StrideCompiler::doesDomainNeedState(ASTNode domainDecl) const {
  const auto *fields = findDynamicDomainFields(domainDecl);
  return fields && !fields->empty();
}

llvm::Constant *StrideCompiler::makeDefaultConstant(ASTNode defaultNode,
                                                    llvm::Type *varType,
                                                    const ScopeStack &scope,
                                                    int depth) {
  if (!defaultNode || !varType || depth > 16) {
    return nullptr;
  }
  if (!defaultNode || !varType) {
    return nullptr;
  }
  llvm::Type *scalarType =
      varType->isArrayTy() ? varType->getArrayElementType() : varType;

  std::function<llvm::Constant *(ASTNode, int)> getScalarConst =
      [&](ASTNode valNode, int curDepth) -> llvm::Constant * {
    if (!valNode || curDepth > 16) {
      return nullptr;
    }
    if (valNode->getNodeType() == AST::Entity) {
      auto entityNode = std::static_pointer_cast<EntityNode>(valNode);
      auto refDecl = std::static_pointer_cast<DeclarationNode>(
          valNode->getCompilerProperty("declaration"));
      if (!refDecl) {
        refDecl = ASTQuery::findDeclarationByName(
            entityNode->getName(), scope, m_tree,
            entityNode->getNamespaceList());
      }
      if (refDecl) {
        ASTNode refVal = refDecl->getPropertyValue("default");
        if (!refVal || refVal->getNodeType() == AST::None) {
          refVal = refDecl->getPropertyValue("value");
        }
        return getScalarConst(refVal, curDepth + 1);
      }
      return nullptr;
    }
    if (!valNode) {
      return nullptr;
    }
    if (valNode->getNodeType() == AST::Int) {
      int64_t val = std::static_pointer_cast<ValueNode>(valNode)->getIntValue();
      if (scalarType->isFloatingPointTy()) {
        return llvm::ConstantFP::get(scalarType, static_cast<double>(val));
      } else if (scalarType->isIntegerTy(64)) {
        return llvm::ConstantInt::get(scalarType, val);
      } else if (scalarType->isIntegerTy(32)) {
        return llvm::ConstantInt::get(scalarType, static_cast<int32_t>(val));
      } else if (scalarType->isIntegerTy(1)) {
        return llvm::ConstantInt::get(scalarType, val != 0 ? 1 : 0);
      } else if (scalarType->isIntegerTy()) {
        return llvm::ConstantInt::get(scalarType, val);
      }
    } else if (valNode->getNodeType() == AST::Real) {
      double val = std::static_pointer_cast<ValueNode>(valNode)->getRealValue();
      if (scalarType->isFloatingPointTy()) {
        return llvm::ConstantFP::get(scalarType, val);
      } else if (scalarType->isIntegerTy(1)) {
        return llvm::ConstantInt::get(scalarType, val != 0.0 ? 1 : 0);
      } else if (scalarType->isIntegerTy(32)) {
        return llvm::ConstantInt::get(scalarType, static_cast<int32_t>(val));
      } else if (scalarType->isIntegerTy()) {
        return llvm::ConstantInt::get(scalarType, static_cast<int64_t>(val));
      }
    } else if (valNode->getNodeType() == AST::Switch) {
      bool val = std::static_pointer_cast<ValueNode>(valNode)->getSwitchValue();
      if (scalarType->isFloatingPointTy()) {
        return llvm::ConstantFP::get(scalarType, val ? 1.0 : 0.0);
      } else if (scalarType->isIntegerTy()) {
        return llvm::ConstantInt::get(scalarType, val ? 1 : 0);
      }
    } else if (valNode->getNodeType() == AST::String) {
      if (scalarType->isStructTy()) {
        std::string val =
            std::static_pointer_cast<ValueNode>(valNode)->getStringValue();
        llvm::Constant *strPtr =
            llvm::cast<llvm::Constant>(Builder->CreateGlobalStringPtr(
                val, "str_lit", 0, TheModule.get()));
        llvm::Constant *lenVal =
            llvm::ConstantInt::get(llvm::Type::getInt32Ty(*TheContext),
                                   static_cast<int32_t>(val.size()));
        return llvm::ConstantStruct::get(
            llvm::cast<llvm::StructType>(scalarType), {strPtr, lenVal});
      }
    }
    return nullptr;
  };

  if (varType->isArrayTy()) {
    auto *arrayType = llvm::cast<llvm::ArrayType>(varType);
    uint64_t numElems = arrayType->getNumElements();
    if (defaultNode->getNodeType() == AST::List) {
      auto children = defaultNode->getChildren();
      if (children.size() != numElems) {
        return nullptr;
      }
      std::vector<llvm::Constant *> initVals;
      initVals.reserve(numElems);
      for (const auto &child : children) {
        llvm::Constant *c = getScalarConst(child, depth);
        initVals.push_back(c ? c : llvm::Constant::getNullValue(scalarType));
      }
      return llvm::ConstantArray::get(arrayType, initVals);
    }
    if (llvm::Constant *scalar = getScalarConst(defaultNode, depth)) {
      std::vector<llvm::Constant *> initVals(numElems, scalar);
      return llvm::ConstantArray::get(arrayType, initVals);
    }
    return nullptr;
  }
  return getScalarConst(defaultNode, depth);
}

bool StrideCompiler::doesNodeNeedState(const CodeAnalysis::TypeTree *node) {
  if (!node) {
    return false;
  }
  // If it has dynamically added domain fields, it needs state!
  if (doesDomainNeedState(node->instance)) {
    return true;
  }
  // Only modules can have persistent state of their own, and only if they have
  // persistent variables. Reactions and loops do not have state of their own.
  if (ASTQuery::isModuleNode(node->instance, {}, m_tree) &&
      !node->persistent.empty()) {
    return true;
  }
  // Any callable needs state if any nested child needs state
  for (const auto &child : node->nodes) {
    if (doesNodeNeedState(&child)) {
      return true;
    }
  }
  return false;
}

const StrideCompiler::StateStructInfo *
StrideCompiler::getStateStructInfo(ASTNode instance) const {
  if (!instance) {
    return nullptr;
  }
  auto it = stateStructMap.find(instance);
  if (it != stateStructMap.end()) {
    return &it->second;
  }
  // Fallback by name
  return getStateStructInfo(ASTQuery::getNodeName(instance));
}

const StrideCompiler::StateStructInfo *
StrideCompiler::getStateStructInfo(const std::string &name) const {
  if (name.empty()) {
    return nullptr;
  }
  // Exact matches must win over substring matches, otherwise
  // "PipelineDomain" can resolve to "ReactionPipelineDomain".
  if (stateStructsIndexed) {
    // The index has every exact match
    auto it = stateStructIndex.find(name);
    if (it != stateStructIndex.end()) {
      return it->second;
    }
  } else {
    const std::string exactStructName = "struct." + name + "_state";
    for (const auto &pair : stateStructMap) {
      if (pair.first && ASTQuery::getNodeName(pair.first) == name) {
        return &pair.second;
      }
      if (pair.second.structType) {
        llvm::StringRef stName = pair.second.structType->getName();
        // LLVM appends ".N" when it renames a duplicate struct type.
        if (stName == exactStructName || stName == name ||
#if LLVM_VERSION_MAJOR >= 16
            stName.starts_with(exactStructName + ".")
#else
            stName.startswith(exactStructName + ".")
#endif
        ) {
          return &pair.second;
        }
      }
    }
  }
  // Substring fallback (e.g. mangled callable names), only if unambiguous.
  const StateStructInfo *match = nullptr;
  for (const auto &pair : stateStructMap) {
    if (pair.second.structType &&
        pair.second.structType->getName().contains(name)) {
      if (match && match != &pair.second) {
        return nullptr;
      }
      match = &pair.second;
    }
  }
  return match;
}

void StrideCompiler::indexStateStructs() {
  // The names the search in getStateStructInfo() matches, in its order: the
  // first struct to match a name keeps it
  stateStructIndex.clear();
  for (const auto &pair : stateStructMap) {
    if (pair.first) {
      stateStructIndex.emplace(ASTQuery::getNodeName(pair.first),
                               &pair.second);
    }
    if (!pair.second.structType) {
      continue;
    }
    const std::string structName = pair.second.structType->getName().str();
    stateStructIndex.emplace(structName, &pair.second);
    // struct.<name>_state, and struct.<name>_state.N when LLVM renamed it
    const std::string prefix = "struct.", suffix = "_state";
    if (structName.compare(0, prefix.size(), prefix) != 0) {
      continue;
    }
    for (size_t at = structName.find(suffix, prefix.size());
         at != std::string::npos; at = structName.find(suffix, at + 1)) {
      const size_t end = at + suffix.size();
      if (end == structName.size() || structName[end] == '.') {
        stateStructIndex.emplace(
            structName.substr(prefix.size(), at - prefix.size()),
            &pair.second);
      }
    }
  }
  stateStructsIndexed = true;
}

const CodeAnalysis::TypeTree *
StrideCompiler::findTypeTreeNode(ASTNode node,
                                 const CodeAnalysis::TypeTree *tree) const {
  if (!node) {
    return nullptr;
  }
  if (!tree) {
    tree = &m_intanceTree;
  }
  if (tree->instance == node) {
    return tree;
  }
  for (const auto &child : tree->nodes) {
    auto *found = findTypeTreeNode(node, &child);
    if (found) {
      return found;
    }
  }
  return nullptr;
}

llvm::Constant *StrideCompiler::StateStructInfo::getDefaultValue(
    const std::string &varName) const {
  auto it = varIndices.find(varName);
  if (it != varIndices.end()) {
    if (defaultConstant) {
      if (auto *elem = defaultConstant->getAggregateElement(it->second)) {
        return elem;
      }
      if (it->second < defaultConstant->getNumOperands()) {
        return llvm::cast<llvm::Constant>(defaultConstant->getOperand(it->second));
      }
    }
    if (structType && it->second < structType->getNumElements()) {
      return llvm::Constant::getNullValue(structType->getElementType(it->second));
    }
  }
  return nullptr;
}

llvm::Constant *StrideCompiler::StateStructInfo::getChildDefaultConstant(
    ASTNode childInstance) const {
  auto it = childIndices.find(childInstance);
  if (it != childIndices.end() && defaultConstant) {
    if (auto *elem = defaultConstant->getAggregateElement(it->second)) {
      return elem;
    }
    if (it->second < defaultConstant->getNumOperands()) {
      return llvm::cast<llvm::Constant>(defaultConstant->getOperand(it->second));
    }
  }
  return nullptr;
}

void StrideCompiler::buildNodeState(const CodeAnalysis::TypeTree &nodeTree) {
  if (!doesNodeNeedState(&nodeTree)) {
    return;
  }

  // First recursively build child state structs
  for (const auto &child : nodeTree.nodes) {
    buildNodeState(child);
  }

  StateStructInfo info;
  std::vector<llvm::Type *> fieldTypes;
  std::vector<llvm::Constant *> defaultFieldValues;

  // 1. Persistent fields for this node's own state (only modules have
  // state of their own)
  if (ASTQuery::isModuleNode(nodeTree.instance, {}, m_tree)) {
    ScopeStack moduleScope;
    std::shared_ptr<DeclarationNode> instDecl;
    if (nodeTree.instance) {
      if (nodeTree.instance->getNodeType() == AST::Declaration ||
          nodeTree.instance->getNodeType() == AST::ArrayDeclaration) {
        instDecl = std::static_pointer_cast<DeclarationNode>(nodeTree.instance);
      } else if (auto declProp =
                     nodeTree.instance->getCompilerProperty("declaration")) {
        if (declProp->getNodeType() == AST::Declaration ||
            declProp->getNodeType() == AST::ArrayDeclaration) {
          instDecl = std::static_pointer_cast<DeclarationNode>(declProp);
        }
      }
      if (!instDecl) {
        instDecl = ASTQuery::findDeclarationForNode(nodeTree.instance, {}, m_tree);
      }
    }
    if (instDecl) {
      auto entities = instDecl->getPropertyValue("entities");
      moduleScope.push_back(
          {instDecl, entities ? entities->getChildren() : std::vector<ASTNode>{}});
    }
    for (const auto &var : nodeTree.persistent) {
      std::string varName = ASTQuery::getNodeName(var.first);
      llvm::Type *varType = nullptr;
      if (var.first &&
          (var.first->getNodeType() == AST::Declaration ||
           var.first->getNodeType() == AST::ArrayDeclaration)) {
        auto varDecl = std::static_pointer_cast<DeclarationNode>(var.first);
        if (var.first->getNodeType() == AST::ArrayDeclaration ||
            varDecl->getEntityType() == "buffer") {
          varType = getLLVMType(varDecl, moduleScope);
        }
      }
      if (!varType && !var.second.empty() && typesMap.find(var.second) != typesMap.end() &&
          !typesMap[var.second]->isVoidTy()) {
        varType = typesMap[var.second];
      } else if (!varType && var.first &&
                 (var.first->getNodeType() == AST::Declaration ||
                  var.first->getNodeType() == AST::ArrayDeclaration)) {
        varType =
            getLLVMType(std::static_pointer_cast<DeclarationNode>(var.first),
                        moduleScope);
      }
      if (!varType || varType->isVoidTy()) {
        varType = realType();
      }
      if (var.first && var.first->getNodeType() == AST::ArrayDeclaration &&
          !varType->isArrayTy()) {
        auto varDecl = std::static_pointer_cast<DeclarationNode>(var.first);
        ScopeStack arrScope = moduleScope;
        if (arrScope.empty()) {
          if (auto parent = varDecl->getCompilerProperty("parent")) {
            if (parent->getNodeType() == AST::Declaration) {
              auto pDecl = std::static_pointer_cast<DeclarationNode>(parent);
              if (auto ents = pDecl->getPropertyValue("entities")) {
                arrScope.push_back({pDecl, ents->getChildren()});
              }
            }
          }
        }
        int arrSize =
            ASTQuery::getEntityDeclaredSize(varDecl, arrScope, m_tree);
        if (arrSize > 0) {
          varType =
              llvm::ArrayType::get(varType, static_cast<uint64_t>(arrSize));
        }
      }
      info.varIndices[varName] = static_cast<unsigned>(fieldTypes.size());
      fieldTypes.push_back(varType);

      llvm::Constant *defaultVal = nullptr;
      if (var.first->getNodeType() == AST::Declaration ||
          var.first->getNodeType() == AST::ArrayDeclaration) {
        auto decl = std::static_pointer_cast<DeclarationNode>(var.first);
        ASTNode defaultNode = decl->getPropertyValue("default");
        if (!defaultNode && decl->getEntityType() == "constant") {
          defaultNode = decl->getPropertyValue("value");
        }
        defaultVal = makeDefaultConstant(defaultNode, varType, moduleScope);
        auto resetProp = decl->getPropertyValue("reset");
        if (resetProp) {
          info.varResetSignals[varName] = ASTQuery::getNodeName(resetProp);
        }
      }
      if (!defaultVal) {
        defaultVal = llvm::Constant::getNullValue(varType);
      }
      defaultFieldValues.push_back(defaultVal);

      // The characters of a String variable (see commitStringWrite)
      if (var.first->getNodeType() == AST::Declaration ||
          var.first->getNodeType() == AST::ArrayDeclaration) {
        auto decl = std::static_pointer_cast<DeclarationNode>(var.first);
        llvm::Type *charsType = decl->getEntityType() == "constant"
                                    ? nullptr
                                    : stringCharsType(decl, varType);
        if (charsType) {
          info.varIndices[stringCharsName(varName)] =
              static_cast<unsigned>(fieldTypes.size());
          fieldTypes.push_back(charsType);
          defaultFieldValues.push_back(llvm::Constant::getNullValue(charsType));
          llvm::Type *statusType = llvm::Type::getInt8Ty(*TheContext);
          info.varIndices[statusName(varName)] =
              static_cast<unsigned>(fieldTypes.size());
          fieldTypes.push_back(statusType);
          defaultFieldValues.push_back(
              llvm::Constant::getNullValue(statusType));
        }
      }
    }
  }

  // 1.5 Dynamic Domain Fields
  if (const auto *dynFields = findDynamicDomainFields(nodeTree.instance)) {
    for (const auto &field : *dynFields) {
      info.varIndices[field.name] = static_cast<unsigned>(fieldTypes.size());
      fieldTypes.push_back(field.type);
      defaultFieldValues.push_back(field.defaultVal);
    }
  }

  // 2. Sub-struct fields for each child node requiring state
  for (const auto &child : nodeTree.nodes) {
    if (doesNodeNeedState(&child)) {
      auto childIt = stateStructMap.find(child.instance);
      if (childIt == stateStructMap.end()) {
        // Fallback by name
        std::string childName =
            child.instance ? ASTQuery::getNodeName(child.instance) : "";
        for (auto it = stateStructMap.begin(); it != stateStructMap.end();
             ++it) {
          if (it->first && ASTQuery::getNodeName(it->first) == childName) {
            childIt = it;
            break;
          }
        }
      }
      if (childIt != stateStructMap.end() && childIt->second.structType &&
          childIt->second.structType->isSized()) {
        info.childIndices[child.instance] =
            static_cast<unsigned>(fieldTypes.size());
        fieldTypes.push_back(childIt->second.structType);
        defaultFieldValues.push_back(
            childIt->second.defaultConstant
                ? childIt->second.defaultConstant
                : llvm::Constant::getNullValue(childIt->second.structType));
      }
    }
  }

  if (!fieldTypes.empty()) {
    std::string name =
        nodeTree.instance ? ASTQuery::getNodeName(nodeTree.instance) : "anon";

    // Validate all fieldTypes are valid and sized
    for (size_t i = 0; i < fieldTypes.size(); ++i) {
      if (!fieldTypes[i] || fieldTypes[i]->isVoidTy() ||
          !fieldTypes[i]->isSized()) {
        LOG_ERROR() << "buildNodeState: fieldType at index " << i
                    << " in struct." << name
                    << "_state is invalid or unsized! Type ptr: "
                    << fieldTypes[i] << " Replacing with Real." << std::endl;
        fieldTypes[i] = realType();
        defaultFieldValues[i] = llvm::Constant::getNullValue(fieldTypes[i]);
      }
    }

    info.structType =
        llvm::StructType::create(*TheContext, "struct." + name + "_state");
    info.structType->setBody(fieldTypes);

    info.defaultConstant =
        llvm::ConstantStruct::get(info.structType, defaultFieldValues);

    const auto &DL = TheModule->getDataLayout();
    if (info.structType->isSized()) {
      const auto *structLayout = DL.getStructLayout(info.structType);
      info.allocSize = DL.getTypeAllocSize(info.structType);
      info.fieldOffsets.resize(fieldTypes.size());
      info.fieldAllocSizes.resize(fieldTypes.size());
      for (size_t i = 0; i < fieldTypes.size(); ++i) {
        info.fieldOffsets[i] =
            structLayout->getElementOffset(static_cast<unsigned>(i));
        info.fieldAllocSizes[i] = DL.getTypeAllocSize(fieldTypes[i]);
      }
    } else {
      LOG_ERROR() << "buildNodeState: struct." << name
                  << "_state is unsized! Calculating fallback field offsets."
                  << std::endl;
      uint64_t currentOffset = 0;
      info.fieldOffsets.resize(fieldTypes.size());
      info.fieldAllocSizes.resize(fieldTypes.size());
      for (size_t i = 0; i < fieldTypes.size(); ++i) {
        uint64_t sz =
            fieldTypes[i]->isSized() ? DL.getTypeAllocSize(fieldTypes[i]) : 8;
        info.fieldOffsets[i] = currentOffset;
        info.fieldAllocSizes[i] = sz;
        currentOffset += sz;
      }
      info.allocSize = currentOffset;
    }

    stateStructMap[nodeTree.instance] = info;
    if (debugEmitter && debugEmitter->isInitialized()) {
      std::vector<std::pair<std::string, llvm::DIType *>> debugFields;
      for (const auto &[varName, idx] : info.varIndices) {
        if (idx < fieldTypes.size()) {
          debugFields.push_back(
              {varName, debugEmitter->getOrCreateTypeForLLVMType(fieldTypes[idx])});
        }
      }
      debugEmitter->createStateStructType("struct." + name + "_state",
                                          debugFields, info.allocSize);
    }
  }
}

void StrideCompiler::buildStateStructTypes(const CodeAnalysis::TypeTree &tree,
                                           ScopeStack &scope, ASTNode root) {
  // However this returns, the index follows the map
  struct IndexAfter {
    StrideCompiler &compiler;
    ~IndexAfter() { compiler.indexStateStructs(); }
  } indexAfter{*this};
  stateStructsIndexed = false;
  if (tree.instance &&
      (tree.instance->getNodeType() == AST::Declaration ||
       tree.instance->getNodeType() == AST::ArrayDeclaration)) {
    auto decl = std::static_pointer_cast<DeclarationNode>(tree.instance);
    if (!ASTQuery::isDomainDefinition(
            ASTQuery::findTypeDeclaration(decl, ScopeStack(), root), scope,
            root)) {
      buildNodeState(tree);
      return;
    }
  } else if (tree.instance) {
    buildNodeState(tree);
    return;
  }

  for (const auto &node : tree.nodes) {
    if (node.instance &&
        (node.instance->getNodeType() == AST::Declaration ||
         node.instance->getNodeType() == AST::ArrayDeclaration)) {
      auto decl = std::static_pointer_cast<DeclarationNode>(node.instance);
      if (ASTQuery::isDomainDefinition(
              ASTQuery::findTypeDeclaration(decl, ScopeStack(), root), scope,
              root)) {
        if (doesDomainNeedState(node.instance)) {
          buildNodeState(node);
        } else {
          for (const auto &funcTree : node.nodes) {
            buildNodeState(funcTree);
          }
        }
        continue;
      }
    }
    buildNodeState(node);
  }
}

void StrideCompiler::initializeDebugInfo(const std::string &primaryRelFile,
                                         const std::string &primaryAbsFile) {
  if (!debugEmitter) {
    debugEmitter = std::make_unique<StrideDebugEmitter>(*TheModule);
  }
  debugEmitter->initialize(primaryRelFile, primaryAbsFile);
  m_debugInfo = true;
}

void StrideCompiler::finalizeDebugInfo() {
  if (debugEmitter) {
    debugEmitter->finalize();
  }
}

