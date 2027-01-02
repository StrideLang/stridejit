// #include "llvm/ADT/StringRef.h"
#include "stride/utils/logger.h"
#include "llvm/ExecutionEngine/JITSymbol.h"
// #include "llvm/ExecutionEngine/Orc/CompileOnDemandLayer.h"
// #include "llvm/ExecutionEngine/Orc/CompileUtils.h"
// #include "llvm/ExecutionEngine/Orc/Core.h"
// #include "llvm/ExecutionEngine/Orc/EPCIndirectionUtils.h"
// #include "llvm/ExecutionEngine/Orc/ExecutionUtils.h"
// #include "llvm/ExecutionEngine/Orc/ExecutorProcessControl.h"
// #include "llvm/ExecutionEngine/Orc/IRCompileLayer.h"
// #include "llvm/ExecutionEngine/Orc/IRTransformLayer.h"
// #include "llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h"
// #include "llvm/ExecutionEngine/Orc/RTDyldObjectLinkingLayer.h"
// #include "llvm/ExecutionEngine/SectionMemoryManager.h"
// #include "llvm/IR/DataLayout.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/raw_ostream.h"
// #include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Verifier.h"
// #include "llvm/Transforms/InstCombine/InstCombine.h"
// #include "llvm/Transforms/Scalar.h"
// #include "llvm/Transforms/Scalar/GVN.h"

#include "stride/stridejit/exprast.hpp"
#include "stride/stridejit/functionast.hpp"
#include "stride/stridejit/stridedebugemitter.hpp"
#include "stride/stridejit/listexprast.hpp"
#include "stride/stridejit/numberexprast.hpp"
#include "stride/stridejit/stridecompiler.hpp"

#include "stride/parser/arraynode.h"
#include "stride/parser/ast.h"
#include "stride/parser/entitynode.h"
#include "stride/parser/expressionnode.h"
#include "stride/parser/memberaccessnode.h"
#include "stride/parser/valuenode.h"
#include "stride/stridejit/bufferspec.hpp"
#include "stride/stridejit/stride_status.h"

#include "stride/utils/astquery.h"

#include <algorithm>
#include <cstring>
#include <iostream>

using namespace strd;

// The cap for a loop whose declaration has no maxIterations at all. It matches
// the default _Loop gives maxIterations in strideroot's CodeGenerators.stride,
// which normally fills it in.
static constexpr int32_t kDefaultMaxIterations = 65536;

FunctionAST::FunctionAST(std::unique_ptr<PrototypeAST> Proto,
                         std::unique_ptr<ExprAST> Body_)
    : Proto(std::move(Proto)) {
  Body.emplace_back(std::move(Body_));
}

FunctionAST::FunctionAST(std::unique_ptr<PrototypeAST> Proto,
                         std::vector<std::unique_ptr<ExprAST>> Body)
    : Proto(std::move(Proto)), Body(std::move(Body)) {}

const PrototypeAST &FunctionAST::getProto() const { return *Proto; }

const std::string &FunctionAST::getName() const { return Proto->getName(); }

void FunctionAST::allocateInternalVariables(StrideCompiler &state,
                                            llvm::Function *TheFunction) {
  // for (const auto &arg :
  //      state.FunctionProtos[std::string(TheFunction->getName())]
  //          ->getInternalArgs()) {
  //   llvm::AllocaInst *Alloca =
  //       state.CreateEntryBlockAlloca(TheFunction, arg.name, arg.llvmType);
  //   state.NamedValues[arg.name] = {Alloca, arg.llvmType};
  // }
  // Allocate non-persistent local internal variables on the stack
  for (const auto &decl : internalVariables) {
    std::string varName = decl->getName();
    if (state.currentFunctionStateInfo &&
        state.currentFunctionStateInfo->varIndices.find(varName) !=
            state.currentFunctionStateInfo->varIndices.end()) {
      // Variable is allocated in state struct; skip local stack alloca
      continue;
    }
    auto defaultNode = decl->getPropertyValue("default");
    if (!defaultNode) {
      defaultNode = decl->getPropertyValue("value");
    }
    if (!defaultNode && decl->getEntityType() == "trigger") {
      // A trigger has no default to write: it is off until something fires it
      defaultNode = std::make_shared<ValueNode>(false, __FILE__, __LINE__);
    }
    if (defaultNode) {
      if (decl->getNodeType() == AST::Declaration) {
        llvm::Type *type = state.getLLVMType(decl);
        // Create entry block stack allocation
        llvm::AllocaInst *alloca =
            state.CreateEntryBlockAlloca(TheFunction, varName, type);
        // Register in NamedValues so VariableExprAST and assignments locate the
        // alloca
        state.NamedValues[varName] = {alloca, type};
        if (state.debugEmitter && state.debugEmitter->isInitialized()) {
          state.debugEmitter->emitLocalVariable(
              *state.Builder, alloca, varName, decl->getRelativeFilename(),
              decl->getAbsoluteFilename(), decl->getLine(), decl->getColumn(),
              state.debugEmitter->getOrCreateTypeForLLVMType(type));
        }

        // Set default values. Should be initialized on every function call as
        // they are not persistent
        // Should we optmize here if values are not modified, or just defer to
        // the compiler?
        if (defaultNode->getNodeType() == AST::Int) {
          int64_t intVal =
              std::static_pointer_cast<ValueNode>(defaultNode)->getIntValue();
          llvm::Value *val = nullptr;
          if (type->isFloatingPointTy()) {
            val = llvm::ConstantFP::get(type, static_cast<double>(intVal));
          } else {
            val = llvm::ConstantInt::get(type, intVal);
          }
          state.Builder->CreateStore(val, alloca);
        } else if (defaultNode->getNodeType() == AST::Real) {
          double realVal =
              std::static_pointer_cast<ValueNode>(defaultNode)->getRealValue();
          llvm::Value *val = nullptr;
          if (type->isIntegerTy()) {
            val = llvm::ConstantInt::get(type, static_cast<int64_t>(realVal));
          } else {
            val = llvm::ConstantFP::get(type, realVal);
          }
          state.Builder->CreateStore(val, alloca);
        } else if (defaultNode->getNodeType() == AST::Switch) {
          bool switchVal = std::static_pointer_cast<ValueNode>(defaultNode)
                               ->getSwitchValue();
          llvm::Value *val = nullptr;
          if (type->isFloatingPointTy()) {
            val = llvm::ConstantFP::get(type, switchVal ? 1.0 : 0.0);
          } else {
            val = llvm::ConstantInt::get(type, switchVal ? 1 : 0);
          }
          state.Builder->CreateStore(val, alloca);
        } else {
          LOG_ERROR() << decl->getRelativeFilename() << ":" << decl->getLine()
                      << ": default of " << varName << " must be a number, a "
                      << "switch or a list: " << defaultNode->toText()
                      << std::endl;
          assert(0 == 1);
        }
      } else if (decl->getNodeType() == AST::ArrayDeclaration) {
        llvm::Type *Int32Ty = state.Builder->getInt32Ty();
        int size = ASTQuery::getEntityDeclaredSize(decl, {}, nullptr);
        llvm::Type *type = state.getLLVMType(decl);

        // TODO support non-literal array sizes. We need to have the tree here,
        // or have previously passed the size so that we know it here.
        llvm::AllocaInst *alloca =
            state.CreateEntryBlockAllocaArray(TheFunction, varName, type, size);
        // TODO optmize when possible for const arrays.
        // llvm::AllocaInst *alloca =
        //     state.CreateEntryBlockAllocaArrayConst(TheFunction, varName,
        //     type, size);
        if (defaultNode->getNodeType() == AST::Int ||
            defaultNode->getNodeType() == AST::Real ||
            defaultNode->getNodeType() == AST::Switch) {
          llvm::Value *Val = nullptr;
          if (defaultNode->getNodeType() == AST::Int) {
            int64_t intVal =
                std::static_pointer_cast<ValueNode>(defaultNode)->getIntValue();
            if (type->isFloatingPointTy()) {
              Val = llvm::ConstantFP::get(type, static_cast<double>(intVal));
            } else {
              Val = llvm::ConstantInt::get(type, intVal);
            }
          } else if (defaultNode->getNodeType() == AST::Real) {
            double realVal = std::static_pointer_cast<ValueNode>(defaultNode)
                                 ->getRealValue();
            if (type->isIntegerTy()) {
              Val = llvm::ConstantInt::get(type, static_cast<int64_t>(realVal));
            } else {
              Val = llvm::ConstantFP::get(type, realVal);
            }
          } else {
            bool switchVal = std::static_pointer_cast<ValueNode>(defaultNode)
                                 ->getSwitchValue();
            if (type->isFloatingPointTy()) {
              Val = llvm::ConstantFP::get(type, switchVal ? 1.0 : 0.0);
            } else {
              Val = llvm::ConstantInt::get(type, switchVal ? 1 : 0);
            }
          }

          auto functionName = TheFunction->getName();
          llvm::BasicBlock *PreLoopBB = state.Builder->GetInsertBlock();

          // Create Basic Blocks for the Loop
          llvm::BasicBlock *CondBB = llvm::BasicBlock::Create(
              *state.TheContext, functionName + "_" + varName + "_loop.cond",
              TheFunction);
          llvm::BasicBlock *BodyBB = llvm::BasicBlock::Create(
              *state.TheContext, functionName + "_" + varName + "_loop.body",
              TheFunction);
          llvm::BasicBlock *IncBB = llvm::BasicBlock::Create(
              *state.TheContext, functionName + "_" + varName + "_loop.inc",
              TheFunction);
          llvm::BasicBlock *EndBB = llvm::BasicBlock::Create(
              *state.TheContext, functionName + "_" + varName + "_loop.end",
              TheFunction);

          // Jump from preceding block into condition block
          state.Builder->CreateBr(CondBB);

          // --- CONDITION BLOCK (Host for the PHI Node) ---
          state.Builder->SetInsertPoint(CondBB);

          // Create the PHI node for loop index 'i'
          llvm::PHINode *CurrI = state.Builder->CreatePHI(Int32Ty, 2, "i");
          CurrI->addIncoming(state.Builder->getInt32(0), PreLoopBB);

          // TODO handle dynamic sizes
          // Condition check:
          llvm::Value *Cmp = state.Builder->CreateICmpSLT(
              CurrI, state.Builder->getInt32(size), "cmp");
          state.Builder->CreateCondBr(Cmp, BodyBB, EndBB);

          // --- BODY BLOCK ---
          state.Builder->SetInsertPoint(BodyBB);

          // Compute pointer to arr[i] using two indices {0, i}
          llvm::Value *IdxList[] = {state.Builder->getInt32(0), CurrI};
          llvm::ArrayType *arrayTy = llvm::ArrayType::get(type, size);
          llvm::Value *ElemPtr = state.Builder->CreateInBoundsGEP(
              arrayTy, alloca, IdxList, "elem.ptr");

          // Store value into array memory
          state.Builder->CreateStore(Val, ElemPtr);
          state.Builder->CreateBr(IncBB);

          // --- INCREMENT BLOCK ---
          state.Builder->SetInsertPoint(IncBB);

          // next_i = i + 1
          llvm::Value *NextI = state.Builder->CreateAdd(
              CurrI, state.Builder->getInt32(1), "next.i");

          // Wire up the 2nd incoming value for the PHI node back in CondBB
          CurrI->addIncoming(NextI, IncBB);

          state.Builder->CreateBr(CondBB);

          // --- END BLOCK ---
          state.Builder->SetInsertPoint(EndBB);

        } else if (defaultNode->getNodeType() == AST::List) {

          for (int i = 0; i < size; i++) {
            llvm::Value *Val = nullptr;
            auto child = defaultNode->getChildren()[i];
            if (child->getNodeType() == AST::Int) {
              int64_t v =
                  std::static_pointer_cast<ValueNode>(child)->getIntValue();
              if (type->isFloatingPointTy()) {
                Val = llvm::ConstantFP::get(type, static_cast<double>(v));
              } else {
                Val = llvm::ConstantInt::get(type, v);
              }
            } else if (child->getNodeType() == AST::Real) {
              double v =
                  std::static_pointer_cast<ValueNode>(child)->getRealValue();
              if (type->isIntegerTy()) {
                Val = llvm::ConstantInt::get(type, static_cast<int64_t>(v));
              } else {
                Val = llvm::ConstantFP::get(type, v);
              }
            } else if (child->getNodeType() == AST::Switch) {
              bool v =
                  std::static_pointer_cast<ValueNode>(child)->getSwitchValue();
              if (type->isFloatingPointTy()) {
                Val = llvm::ConstantFP::get(type, v ? 1.0 : 0.0);
              } else {
                Val = llvm::ConstantInt::get(type, v ? 1 : 0);
              }
            }
            assert(Val != nullptr);

            // Compute pointer to arr[i] using two indices {0, i}
            llvm::Value *IdxList[] = {state.Builder->getInt32(0),
                                      state.Builder->getInt32(i)};
            llvm::ArrayType *arrayTy = llvm::ArrayType::get(type, size);
            llvm::Value *ElemPtr = state.Builder->CreateInBoundsGEP(
                arrayTy, alloca, IdxList, "elem.ptr");

            // Store value into array memory
            state.Builder->CreateStore(Val, ElemPtr);
          }

        } else {
          LOG_ERROR() << decl->getRelativeFilename() << ":" << decl->getLine()
                      << ": default of " << varName << " must be a number, a "
                      << "switch or a list: " << defaultNode->toText()
                      << std::endl;
          assert(0 == 1);
        }

        // Register in NamedValues so VariableExprAST and assignments locate the
        // alloca
        state.NamedValues[varName] = {alloca, llvm::ArrayType::get(type, size)};
        if (state.debugEmitter && state.debugEmitter->isInitialized()) {
          state.debugEmitter->emitLocalVariable(
              *state.Builder, alloca, varName, decl->getRelativeFilename(),
              decl->getAbsoluteFilename(), decl->getLine(), decl->getColumn(),
              state.debugEmitter->getOrCreateTypeForLLVMType(alloca->getAllocatedType()));
        }
      }
    }
  }
}

llvm::Function *FunctionAST::codegen(StrideCompiler &state) {

  // Record the function arguments in the NamedValues map.
  state.NamedValues.clear();
  state.argumentArraySizes.clear();
  state.PortEntityMap.clear();
  // For the errors found in the body
  state.currentModule = callType == CallableType::Module && funcInstance
                            ? ASTQuery::getNodeName(funcInstance)
                            : std::string();
  state.currentStatement.clear();
  // Transfer ownership of the prototype to the FunctionProtos map, but keep a
  // reference to it for use below.
  auto &P = *Proto;
  std::string protoName = P.getName();
  llvm::Function *TheFunction = state.getFunctionInModule(protoName);
  if (!TheFunction) {
    P.callType = callType;
    TheFunction = P.codegen(state);
    if (Logger::isDebugEnabled() && TheFunction) {
      std::string s;
      llvm::raw_string_ostream rso(s);
      TheFunction->print(rso);
      LOG_DEBUG() << rso.str() << "\n";
    }
  }
  if (Proto &&
      state.FunctionProtos.find(protoName) == state.FunctionProtos.end()) {
    state.FunctionProtos[protoName] = std::move(Proto);
  }
  // If this is an operator, install it.
  if (P.isBinaryOp())
    state.BinopPrecedence[P.getOperatorName()] = P.getBinaryPrecedence();
  // Create a new basic block to start insertion into.
  llvm::BasicBlock *BB =
      llvm::BasicBlock::Create(*state.TheContext, "entry", TheFunction);
  state.Builder->SetInsertPoint(BB);

  llvm::DISubprogram *subprogram = nullptr;
  if (state.debugEmitter && state.debugEmitter->isInitialized() && TheFunction) {
    std::string dispName = !displayName.empty() ? displayName : protoName;
    int fnLine = line > 0 ? line : (funcInstance ? funcInstance->getLine() : 1);
    int fnCol = column > 0 ? column : (funcInstance ? funcInstance->getColumn() : 1);
    std::string relFile = !relativeFilename.empty() ? relativeFilename
        : (funcInstance ? funcInstance->getRelativeFilename() : "");
    std::string absFile = !absoluteFilename.empty() ? absoluteFilename
        : (funcInstance ? funcInstance->getAbsoluteFilename() : "");

    subprogram = state.debugEmitter->createSubprogram(
        TheFunction, dispName, protoName, relFile, absFile, fnLine, fnLine);
    state.debugEmitter->pushScope(subprogram);
    state.debugEmitter->clearLocation(*state.Builder);
  }

  auto argTypes = P.getUsedArgsTypes();

  int i = 0;
  std::string argNames;
  for (auto &Arg : TheFunction->args()) {
    auto argType = argTypes[i];
    // TODO verify how this interacts with the other NamedValues setting in
    // allocateInternalVariables and other places
    state.NamedValues[std::string(Arg.getName())] = {&Arg, argType};
    i++;
    if (!argNames.empty()) {
      argNames += ", ";
    }
    argNames += std::string(Arg.getName());
  }
  // The arrays whose size another argument brings
  const auto usedArgs = P.getUsedArgs();
  for (size_t argIndex = 0;
       argIndex < usedArgs.size() && argIndex < TheFunction->arg_size();
       ++argIndex) {
    const auto &sizeName = usedArgs[argIndex]->arraySizeArgument;
    if (sizeName.empty()) {
      continue;
    }
    for (auto &Arg : TheFunction->args()) {
      if (Arg.getName() == sizeName && Arg.getType()->isIntegerTy()) {
        state.argumentArraySizes[TheFunction->getArg(argIndex)] = &Arg;
      }
    }
  }
  if (Logger::isDebugEnabled()) {
    std::string where = !relativeFilename.empty()
                            ? relativeFilename
                            : (funcInstance ? funcInstance->getRelativeFilename()
                                            : std::string());
    int whereLine =
        line > 0 ? line : (funcInstance ? funcInstance->getLine() : -1);
    LOG_DEBUG() << "codegen " << callableTypeName(callType) << " "
                << (displayName.empty() ? protoName : displayName) << " ("
                << protoName << ") at "
                << (where.empty() ? std::string("?") : where) << ":"
                << whereLine << " args: " << argNames << std::endl;
  }

  llvm::Value *prevFunctionStatePtr = state.currentFunctionStatePtr;
  const StrideCompiler::StateStructInfo *prevFunctionStateInfo =
      state.currentFunctionStateInfo;
  // A domain function records statuses in its domain's word (set below,
  // when its state has one). Any other callable gathers them in a local and
  // returns it, and its caller records the returned status in turn, so a
  // status from deep inside a module still reaches the domain.
  llvm::Value *prevStatusPtr = state.statusPtr;
  llvm::Value *prevStatusLogPtr = state.statusLogPtr;
  llvm::Value *prevStatusCountPtr = state.statusCountPtr;
  state.statusPtr = nullptr;
  state.statusLogPtr = nullptr;
  state.statusCountPtr = nullptr;
  llvm::AllocaInst *calleeStatus = nullptr;
  if (callType == CallableType::DomainFunction) {
    std::string domName = P.getName();
    for (const char *suffix : {"_process", "_init", "_reset", "_cleanup", "_stop"}) {
      size_t pos = domName.find(suffix);
      if (pos != std::string::npos) {
        domName = domName.substr(0, pos);
        break;
      }
    }
    state.isCurrentDomainInterrupt =
        (P.getName().find("_process") != std::string::npos) &&
        (state.interruptDomains.count(domName) > 0);
    if (P.getName() == domName + "_reset") {
      auto ownersIt = state.sharedModuleStateOwners.find(domName);
      if (ownersIt != state.sharedModuleStateOwners.end()) {
        for (const auto &inst : ownersIt->second) {
          auto gvIt = state.sharedModuleStateGlobals.find(inst);
          const auto *info = state.getStateStructInfo(inst);
          if (gvIt != state.sharedModuleStateGlobals.end() && gvIt->second &&
              info && info->structType) {
            llvm::Constant *initConst =
                info->defaultConstant
                    ? info->defaultConstant
                    : llvm::Constant::getNullValue(info->structType);
            state.Builder->CreateStore(initConst, gvIt->second);
          }
        }
      }
    }
  } else {
    calleeStatus = state.CreateEntryBlockAlloca(
        TheFunction, "callable_status", state.Builder->getInt8Ty());
    state.Builder->CreateStore(state.Builder->getInt8(0), calleeStatus);
    state.statusPtr = calleeStatus;
  }

  if (hasState) {
    auto stateArgIt = state.NamedValues.find("__state");
    if (stateArgIt != state.NamedValues.end()) {
      state.currentFunctionStatePtr = stateArgIt->second.first;

      state.currentFunctionStateInfo = state.getStateStructInfo(funcInstance);
      if (!state.currentFunctionStateInfo) {
        LOG_DEBUG() << protoName
                    << " has a __state argument but no state struct layout"
                    << std::endl;
      }

      std::string searchName = P.getName();
      {
        size_t pos = searchName.find("_process");
        if (pos != std::string::npos) {
          searchName = searchName.substr(0, pos);
        } else {
          pos = searchName.find("_init");
          if (pos != std::string::npos) {
            searchName = searchName.substr(0, pos);
          }
        }
      }
      if (!state.currentFunctionStateInfo && state.m_tree) {
        state.currentFunctionStateInfo = state.getStateStructInfo(searchName);

        if (!state.currentFunctionStateInfo) {
          state.currentFunctionStateInfo = state.getStateStructInfo(
              ASTQuery::findDeclarationByName(searchName, {}, state.m_tree));
        }
      }

      if (state.currentFunctionStateInfo &&
          state.currentFunctionStateInfo->structType) {
        // All of them before any reset, whose switch may be one of them
        for (const auto &[varName, idx] :
             state.currentFunctionStateInfo->varIndices) {
          state.NamedValues[varName] = {
              state.Builder->CreateStructGEP(
                  state.currentFunctionStateInfo->structType,
                  state.currentFunctionStatePtr, idx, varName + "_ptr"),
              state.currentFunctionStateInfo->structType->getElementType(idx)};
        }
        for (const auto &[varName, idx] :
             state.currentFunctionStateInfo->varIndices) {
          llvm::Type *elemTy =
              state.currentFunctionStateInfo->structType->getElementType(idx);
          llvm::Value *fieldPtr = state.NamedValues[varName].first;
          if (callType == CallableType::DomainFunction) {
            if (varName == StrideCompiler::statusName(searchName)) {
              state.statusPtr = fieldPtr;
            } else if (varName == StrideCompiler::statusLogName(searchName)) {
              state.statusLogPtr = fieldPtr;
            } else if (varName ==
                       StrideCompiler::statusCountName(searchName)) {
              state.statusCountPtr = fieldPtr;
            }
          }

          // Independent Variable Resets:
          // When a persistent variable specifies a reset property (e.g. signal Total { reset: Reset }),
          // and that reset signal/switch is available in the function's scope, emit a conditional check
          // at function entry to restore its compile-time default value if the reset condition is active.
          std::string resetSignalName;
          auto resetSigIt =
              state.currentFunctionStateInfo->varResetSignals.find(varName);
          if (resetSigIt !=
              state.currentFunctionStateInfo->varResetSignals.end()) {
            resetSignalName = resetSigIt->second;
          } else {
            const std::string &targetVarName = varName;
            auto varDeclIt = std::find_if(
                internalVariables.begin(), internalVariables.end(),
                [&targetVarName](const std::shared_ptr<DeclarationNode> &d) {
                  return d && d->getName() == targetVarName;
                });
            if (varDeclIt != internalVariables.end()) {
              auto resetProp = (*varDeclIt)->getPropertyValue("reset");
              if (resetProp) {
                resetSignalName = ASTQuery::getNodeName(resetProp);
              }
            }
          }

          if (!resetSignalName.empty()) {
            auto resetIt = state.NamedValues.find(resetSignalName);
            if (resetIt != state.NamedValues.end()) {
              llvm::Value *resetVal = resetIt->second.first;
              if (resetVal->getType()->isPointerTy()) {
                llvm::Type *valTy = resetIt->second.second.value_or(
                    llvm::Type::getInt1Ty(*state.TheContext));
                resetVal = state.Builder->CreateLoad(
                    valTy, resetVal,
                    resetSignalName + "_val");
              }
              llvm::Value *cond = resetVal;
              if (cond->getType()->isFloatingPointTy()) {
                cond = state.Builder->CreateFCmpONE(
                    cond, llvm::ConstantFP::get(cond->getType(), 0.0),
                    "reset_cond");
              } else if (cond->getType()->isIntegerTy() &&
                         !cond->getType()->isIntegerTy(1)) {
                cond = state.Builder->CreateICmpNE(
                    cond, llvm::ConstantInt::get(cond->getType(), 0),
                    "reset_cond");
              }
              llvm::Constant *defaultVal =
                  state.currentFunctionStateInfo->getDefaultValue(varName);
              if (defaultVal) {
                llvm::BasicBlock *resetBB = llvm::BasicBlock::Create(
                    *state.TheContext, varName + "_reset", TheFunction);
                llvm::BasicBlock *contBB = llvm::BasicBlock::Create(
                    *state.TheContext, varName + "_cont", TheFunction);

                state.Builder->CreateCondBr(cond, resetBB, contBB);
                state.Builder->SetInsertPoint(resetBB);
                state.Builder->CreateStore(defaultVal, fieldPtr);
                state.Builder->CreateBr(contBB);
                state.Builder->SetInsertPoint(contBB);
              }
            }
          }
          if (state.debugEmitter && subprogram) {
            std::string relFile = !relativeFilename.empty()
                ? relativeFilename
                : (funcInstance ? funcInstance->getRelativeFilename() : "");
            std::string absFile = !absoluteFilename.empty()
                ? absoluteFilename
                : (funcInstance ? funcInstance->getAbsoluteFilename() : "");
            state.debugEmitter->emitLocalVariable(
                *state.Builder, fieldPtr, varName, relFile, absFile,
                line > 0 ? line : 1, column > 0 ? column : 1,
                state.debugEmitter->getOrCreateTypeForLLVMType(elemTy), subprogram);
          }
          LOG_DEBUG() << protoName << ": state variable " << varName
                      << " lives in __state" << std::endl;
        }
      }
    }
  } else {
    state.currentFunctionStatePtr = nullptr;
    state.currentFunctionStateInfo = nullptr;
  }

  // Pre Body
  // Before actual function code there is some work done to loops to manage the
  // iteration and to functions that have packed arguments, to unpack them. For
  // everything else, local variables need to be allocated

  // For loops
  std::map<std::string, llvm::Value *> OldVals;
  std::map<std::string, llvm::PHINode *> PHIVariables;
  llvm::BasicBlock *LoopBB = nullptr;
  llvm::BasicBlock *LoopAfterBB = nullptr;
  llvm::BasicBlock *ReactionExitBB = nullptr;
  int64_t itStart = 0, itLimit = 0, itIncrement = 0;
  std::string itName;

  struct LoopArrayIteratorInfo {
    std::string name;
    std::string targetEntityName;
    llvm::Type *elemType = nullptr;
    llvm::Value *basePtr = nullptr;
    llvm::Value *offsetVal = nullptr;
    llvm::Value *strideVal = nullptr;
    llvm::Value *tripCountVal = nullptr;
    std::string doneName;
    bool isUnitStride = false;
    std::shared_ptr<DeclarationNode> decl;
  };
  struct LoopSequenceInfo {
    std::string name;
    llvm::Type *valType = nullptr;
    llvm::Value *fromVal = nullptr;
    llvm::Value *limitVal = nullptr;
    llvm::Value *stepVal = nullptr;
    llvm::Value *tripCountVal = nullptr;
    llvm::PHINode *phiNode = nullptr;
    std::string doneName;
    std::shared_ptr<DeclarationNode> decl;
  };
  std::vector<LoopArrayIteratorInfo> loopArrayIterators;
  std::vector<LoopSequenceInfo> loopSequences;
  llvm::PHINode *loopIndexPHI = nullptr;
  llvm::Value *loopTripCount = nullptr;
  // The most iterations a loop may run (maxIterations). Set for a loop that
  // has nothing else to stop it but its terminateWhen, and for one whose
  // maxIterations is written out. Running into it ends the loop and reports
  // STRIDE_STATUS_ITERATION_LIMIT.
  llvm::Value *loopIterationCap = nullptr;

  if (callType == CallableType::DomainFunction) {
    allocateInternalVariables(state, TheFunction);
    if (state.hasConfiguration(StrideConfig::PACK_DOMAIN_FUNCTION_EXTERNAL)) {

      llvm::BasicBlock *EntryBB = &TheFunction->getEntryBlock();
      state.Builder->SetInsertPoint(EntryBB);
      auto arg = TheFunction->getArg(TheFunction->arg_size() - 1);
      if (Logger::isDebugEnabled()) {
        std::string s;
        llvm::raw_string_ostream rso(s);
        EntryBB->print(rso);
        arg->print(rso);
        arg->getType()->print(rso);
        LOG_DEBUG() << rso.str() << "\n";
      }
      int argCounter = 0;
      for (const auto &externalArg : P.getExternalArgs()) {
        //        auto alloca =
        //        state.Builder->CreateAlloca(externalArg.llvmType, nullptr,
        //                                                  externalArg.name);
        std::vector<llvm::Value *> idxList;
        idxList.push_back(
            llvm::ConstantInt::get(*state.TheContext, llvm::APInt(64, 0)));
        idxList.push_back(llvm::ConstantInt::get(*state.TheContext,
                                                 llvm::APInt(32, argCounter)));
        llvm::Value *out =
            state.Builder->CreateGEP(arg->getType(), arg, idxList);
        out = state.Builder->CreateLoad(externalArg.llvmType, std::move(out),
                                        externalArg.name);

        state.NamedValues[externalArg.name] = {out, externalArg.llvmType};
        argCounter++;
      }
    }
  } else if (callType == CallableType::Loop) {
    llvm::Function *TheFunction = state.Builder->GetInsertBlock()->getParent();
    llvm::BasicBlock *PreheaderBB = state.Builder->GetInsertBlock();
    LoopBB = llvm::BasicBlock::Create(*state.TheContext, "loop", TheFunction);

    std::shared_ptr<DeclarationNode> loopDecl;
    if (funcInstance && funcInstance->getNodeType() == AST::Declaration) {
      loopDecl = std::static_pointer_cast<DeclarationNode>(funcInstance);
    } else {
      if (funcInstance) {
        if (auto declProp = funcInstance->getCompilerProperty("declaration")) {
          if (declProp->getNodeType() == AST::Declaration) {
            loopDecl = std::static_pointer_cast<DeclarationNode>(declProp);
          }
        }
      }
      if (!loopDecl && funcInstance && funcInstance->getNodeType() == AST::Function &&
          state.m_tree) {
        loopDecl = ASTQuery::findDeclarationByName(
            std::static_pointer_cast<FunctionNode>(funcInstance)->getName(), {},
            state.m_tree, {});
      }
      if (!loopDecl && state.m_tree) {
        loopDecl =
            ASTQuery::findDeclarationByName(P.getName(), {}, state.m_tree, {});
      }
    }
    auto entitiesNode =
        loopDecl ? loopDecl->getPropertyValue("entities") : nullptr;
    ScopeStack loopScope;
    if (loopDecl && entitiesNode && entitiesNode->getNodeType() == AST::List) {
      loopScope.push_back({loopDecl, entitiesNode->getChildren()});
    }

    // Alias port names and port entity names for _size and _rate in NamedValues
    if (loopDecl) {
      if (auto portsNode = loopDecl->getPropertyValue("ports")) {
        for (const auto &port : portsNode->getChildren()) {
          if (port->getNodeType() == AST::Declaration) {
            auto portDecl = std::static_pointer_cast<DeclarationNode>(port);
            std::string portName = portDecl->getName();
            auto portEntity = portDecl->getPropertyValue("entity");
            std::string entityName =
                portEntity ? ASTQuery::getNodeName(portEntity) : "";
            if (!portName.empty() && !entityName.empty()) {
              for (const std::string &suffix : {"_size", "_rate"}) {
                auto pIt = state.NamedValues.find(portName + suffix);
                auto eIt = state.NamedValues.find(entityName + suffix);
                if (pIt != state.NamedValues.end() &&
                    eIt == state.NamedValues.end()) {
                  state.NamedValues[entityName + suffix] = pIt->second;
                } else if (eIt != state.NamedValues.end() &&
                           pIt == state.NamedValues.end()) {
                  state.NamedValues[portName + suffix] = eIt->second;
                }
              }
            }
          }
        }
      }
    }

    // Output ports are caller-allocated pointers, so they don't go through the
    // internal variable default initialization. A loop is reset on every
    // execution, so write the declared default of each output entity into its
    // pointer before entering the loop body.
    if (entitiesNode) {
      for (const auto &outArg : P.getOutArgs()) {
        auto outIt = state.NamedValues.find(outArg.name);
        if (outIt == state.NamedValues.end() ||
            !outIt->second.first->getType()->isPointerTy()) {
          continue;
        }
        auto outDecl =
            ASTQuery::findDeclarationByName(outArg.name, loopScope, nullptr);
        auto defaultNode =
            outDecl ? outDecl->getPropertyValue("default") : nullptr;
        llvm::Type *outType = outArg.llvmType;
        // An array output (Output[OutputPort.size]) is the caller's array,
        // passed as a pointer to its first element: it is not prefilled, so
        // entries the loop does not write keep their values
        if (!defaultNode || !outType || outType->isArrayTy() ||
            (outDecl && outDecl->getNodeType() == AST::ArrayDeclaration)) {
          continue;
        }
        llvm::Constant *defaultVal = nullptr;
        if (defaultNode->getNodeType() == AST::Switch) {
          bool v = std::static_pointer_cast<ValueNode>(defaultNode)
                       ->getSwitchValue();
          if (outType->isFloatingPointTy()) {
            defaultVal = llvm::ConstantFP::get(outType, v ? 1.0 : 0.0);
          } else if (outType->isIntegerTy()) {
            defaultVal = llvm::ConstantInt::get(outType, v ? 1 : 0);
          }
        } else if (defaultNode->getNodeType() == AST::Int) {
          int64_t v =
              std::static_pointer_cast<ValueNode>(defaultNode)->getIntValue();
          if (outType->isFloatingPointTy()) {
            defaultVal = llvm::ConstantFP::get(outType, double(v));
          } else if (outType->isIntegerTy()) {
            defaultVal = llvm::ConstantInt::get(outType, v, true);
          }
        } else if (defaultNode->getNodeType() == AST::Real) {
          double v =
              std::static_pointer_cast<ValueNode>(defaultNode)->getRealValue();
          if (outType->isFloatingPointTy()) {
            defaultVal = llvm::ConstantFP::get(outType, v);
          } else if (outType->isIntegerTy()) {
            defaultVal = llvm::ConstantInt::get(outType, int64_t(v), true);
          }
        }
        if (defaultVal) {
          state.Builder->CreateStore(defaultVal, outIt->second.first);
        }
      }
    }

    // A number, switch or real default as a constant of type, or null
    auto defaultConstant = [](ASTNode node,
                              llvm::Type *type) -> llvm::Constant * {
      if (!node || !type) {
        return nullptr;
      }
      double real = 0.0;
      if (node->getNodeType() == AST::Int) {
        real = double(std::static_pointer_cast<ValueNode>(node)->getIntValue());
      } else if (node->getNodeType() == AST::Real) {
        real = std::static_pointer_cast<ValueNode>(node)->getRealValue();
      } else if (node->getNodeType() == AST::Switch) {
        real = std::static_pointer_cast<ValueNode>(node)->getSwitchValue()
                   ? 1.0
                   : 0.0;
      } else {
        return nullptr;
      }
      if (type->isFloatingPointTy()) {
        return llvm::ConstantFP::get(type, real);
      }
      if (type->isIntegerTy(1)) {
        return llvm::ConstantInt::get(type, real != 0.0 ? 1 : 0);
      }
      if (type->isIntegerTy()) {
        return llvm::ConstantInt::get(type, int64_t(real), true);
      }
      return nullptr;
    };

    // Allocate any local non-port ArrayDeclarations in PreheaderBB. A loop is
    // reset on every execution, so each array starts from its default (one
    // value for every element, or a list), or from 0 like every other signal
    // without one: never from what the stack held
    for (const auto &decl : internalVariables) {
      if (decl && decl->getNodeType() == AST::ArrayDeclaration) {
        std::string varName = decl->getName();
        if (state.NamedValues.find(varName) != state.NamedValues.end()) {
          continue;
        }
        int sz = ASTQuery::getEntityDeclaredSize(decl, loopScope, state.m_tree);
        if (sz <= 0)
          sz = 1;
        llvm::Type *elemTy = state.getLLVMType(decl);
        llvm::AllocaInst *alloca = state.CreateEntryBlockAllocaArray(
            TheFunction, varName, elemTy, sz);
        if (elemTy && elemTy->isSized()) {
          auto defaultNode = decl->getPropertyValue("default");
          std::vector<llvm::Constant *> elements(
              sz, llvm::Constant::getNullValue(elemTy));
          if (defaultNode && defaultNode->getNodeType() == AST::List) {
            const auto &children = defaultNode->getChildren();
            for (size_t i = 0; i < children.size() && i < elements.size();
                 ++i) {
              if (auto *c = defaultConstant(children[i], elemTy)) {
                elements[i] = c;
              }
            }
          } else if (auto *c = defaultConstant(defaultNode, elemTy)) {
            std::fill(elements.begin(), elements.end(), c);
          }
          state.Builder->CreateStore(
              llvm::ConstantArray::get(llvm::ArrayType::get(elemTy, sz),
                                       elements),
              alloca);
        }
        OldVals[varName] = nullptr;
        state.NamedValues[varName] = {alloca, llvm::ArrayType::get(elemTy, sz)};
      }
    }

    llvm::Type *i32Ty = llvm::Type::getInt32Ty(*state.TheContext);

    auto castToTarget = [&](llvm::Value *val,
                            llvm::Type *targetType) -> llvm::Value * {
      if (!val || !targetType || val->getType() == targetType)
        return val;
      if (val->getType()->isIntegerTy() && targetType->isFloatingPointTy()) {
        return state.Builder->CreateSIToFP(val, targetType, "loop.sitofp");
      }
      if (val->getType()->isFloatingPointTy() && targetType->isIntegerTy()) {
        return state.Builder->CreateFPToSI(val, targetType, "loop.fptosi");
      }
      if (val->getType()->isIntegerTy() && targetType->isIntegerTy()) {
        return state.Builder->CreateIntCast(val, targetType, true,
                                            "loop.intcast");
      }
      if (val->getType()->isFloatingPointTy() &&
          targetType->isFloatingPointTy()) {
        return state.Builder->CreateFPCast(val, targetType, "loop.fpcast");
      }
      return val;
    };

    // Evaluate loop bound/step/offset/stride expressions once in PreheaderBB
    std::function<llvm::Value *(ASTNode, llvm::Type *)> evalLoopPropExpr =
        [&](ASTNode exprNode, llvm::Type *targetType) -> llvm::Value * {
      if (!exprNode || exprNode->getNodeType() == AST::None)
        return nullptr;
      if (exprNode->getNodeType() == AST::Int) {
        int64_t v =
            std::static_pointer_cast<ValueNode>(exprNode)->getIntValue();
        if (targetType->isFloatingPointTy())
          return llvm::ConstantFP::get(targetType, static_cast<double>(v));
        return llvm::ConstantInt::get(targetType, v, true);
      }
      if (exprNode->getNodeType() == AST::Real) {
        double v =
            std::static_pointer_cast<ValueNode>(exprNode)->getRealValue();
        if (targetType->isFloatingPointTy())
          return llvm::ConstantFP::get(targetType, v);
        return llvm::ConstantInt::get(targetType, static_cast<int64_t>(v),
                                      true);
      }
      if (exprNode->getNodeType() == AST::MemberAccess) {
        auto ma = std::static_pointer_cast<MemberAccessNode>(exprNode);
        std::string key = ma->getEntity() + "_" + ma->getPropertyName();
        auto it = state.NamedValues.find(key);
        if (it != state.NamedValues.end()) {
          llvm::Value *v = it->second.first;
          if (v && v->getType()->isPointerTy()) {
            llvm::Type *loadTy = it->second.second.value_or(targetType);
            v = state.Builder->CreateLoad(loadTy, v, key + ".val");
          }
          return castToTarget(v, targetType);
        }
        if (ma->getPropertyName() == "size") {
          auto targetDecl = ASTQuery::findDeclarationByName(
              ma->getEntity(), loopScope, state.m_tree);
          if (targetDecl) {
            if (targetDecl->getNodeType() == AST::ArrayDeclaration) {
              if (auto arrIdx = targetDecl->getArrayIndex()) {
                if (arrIdx->index() &&
                    !arrIdx->index()->getChildren().empty()) {
                  auto idxChild = arrIdx->index()->getChildren()[0];
                  if (idxChild != exprNode) {
                    if (llvm::Value *v =
                            evalLoopPropExpr(idxChild, targetType)) {
                      return v;
                    }
                  }
                }
              }
              std::vector<LangError> errs;
              int sz = ASTQuery::getEntityDeclaredSize(
                  targetDecl, loopScope, state.m_tree, &errs);
              if (errs.empty() && sz > 0) {
                return castToTarget(state.Builder->getInt32(sz), targetType);
              }
            } else if (targetDecl->getEntityType() == "buffer") {
              auto spec = BufferSpec::fromDeclaration(targetDecl, state.m_tree);
              int64_t bufSize =
                  spec.frameSize > 0 ? spec.frameSize : spec.capacity;
              if (bufSize > 0) {
                return castToTarget(state.Builder->getInt32(bufSize),
                                    targetType);
              }
            }
          }
        }
        return nullptr;
      }
      if (exprNode->getNodeType() == AST::Entity) {
        std::string entName = ASTQuery::getNodeName(exprNode);
        auto it = state.NamedValues.find(entName);
        if (it != state.NamedValues.end() && it->second.first) {
          llvm::Value *v = it->second.first;
          if (v->getType()->isPointerTy()) {
            llvm::Type *loadTy = it->second.second.value_or(targetType);
            v = state.Builder->CreateLoad(loadTy, v, entName + ".snap");
          }
          return castToTarget(v, targetType);
        }
        if (state.globalExists(entName)) {
          auto global = state.getGlobal(entName);
          llvm::Type *loadTy = global.second.value_or(targetType);
          llvm::Value *v = state.Builder->CreateLoad(
              loadTy, global.first, entName + ".snap");
          return castToTarget(v, targetType);
        }
        if (auto cDecl = ASTQuery::findDeclarationByName(entName, loopScope,
                                                         state.m_tree)) {
          if (cDecl->getEntityType() == "constant") {
            if (auto valProp = cDecl->getPropertyValue("value")) {
              return evalLoopPropExpr(valProp, targetType);
            }
          }
        }
        return nullptr;
      }
      if (exprNode->getNodeType() == AST::Expression) {
        auto expr = std::static_pointer_cast<ExpressionNode>(exprNode);
        if (expr->isUnary()) {
          if (expr->getExpressionType() == ExpressionNode::UnaryMinus) {
            llvm::Value *op = evalLoopPropExpr(expr->getValue(), targetType);
            if (!op)
              return nullptr;
            return targetType->isFloatingPointTy()
                       ? state.Builder->CreateFNeg(op, "loop.fneg")
                       : state.Builder->CreateNeg(op, "loop.neg");
          }
          return nullptr;
        }
        llvm::Value *L = evalLoopPropExpr(expr->getLeft(), targetType);
        llvm::Value *R = evalLoopPropExpr(expr->getRight(), targetType);
        if (!L || !R)
          return nullptr;
        bool isFloat = targetType->isFloatingPointTy();
        switch (expr->getExpressionType()) {
        case ExpressionNode::Add:
          return isFloat ? state.Builder->CreateFAdd(L, R, "loop.fadd")
                         : state.Builder->CreateAdd(L, R, "loop.add");
        case ExpressionNode::Subtract:
          return isFloat ? state.Builder->CreateFSub(L, R, "loop.fsub")
                         : state.Builder->CreateSub(L, R, "loop.sub");
        case ExpressionNode::Multiply:
          return isFloat ? state.Builder->CreateFMul(L, R, "loop.fmul")
                         : state.Builder->CreateMul(L, R, "loop.mul");
        case ExpressionNode::Divide:
          return isFloat ? state.Builder->CreateFDiv(L, R, "loop.fdiv")
                         : state.Builder->CreateSDiv(L, R, "loop.sdiv");
        default:
          return nullptr;
        }
      }
      return nullptr;
    };

    auto getPreferredProp = [](const std::shared_ptr<DeclarationNode> &d,
                               const std::string &primary,
                               const std::string &fallback) -> ASTNode {
      ASTNode p1 = d->getPropertyValue(primary);
      ASTNode p2 = d->getPropertyValue(fallback);
      bool p1Default = !p1 || p1->getNodeType() == AST::None ||
                       p1->getCompilerProperty("defaultFilled") != nullptr;
      bool p2Default = !p2 || p2->getNodeType() == AST::None ||
                       p2->getCompilerProperty("defaultFilled") != nullptr;
      if (!p1Default)
        return p1;
      if (!p2Default)
        return p2;
      return (p1 && p1->getNodeType() != AST::None) ? p1 : p2;
    };

    // Collect and pre-evaluate array iterators and sequences in PreheaderBB
    for (const auto &decl : internalVariables) {
      if (!decl)
        continue;
      if (decl->getEntityType() == "iterator") {
        auto entityProp = decl->getPropertyValue("entity");
        if (entityProp && entityProp->getNodeType() != AST::None) {
          LoopArrayIteratorInfo info;
          info.name = decl->getName();
          info.targetEntityName = ASTQuery::getNodeName(entityProp);
          info.decl = decl;
          if (auto doneProp = decl->getPropertyValue("done")) {
            if (doneProp->getNodeType() == AST::Entity) {
              info.doneName = ASTQuery::getNodeName(doneProp);
            }
          }
          auto targetIt = state.NamedValues.find(info.targetEntityName);
          if (targetIt != state.NamedValues.end()) {
            info.basePtr = targetIt->second.first;
            info.elemType = targetIt->second.second.value_or(nullptr);
          } else if (state.globalExists(info.targetEntityName)) {
            auto global = state.getGlobal(info.targetEntityName);
            info.basePtr = global.first;
            info.elemType = global.second.value_or(nullptr);
          }
          if (info.elemType && info.elemType->isArrayTy()) {
            info.elemType = info.elemType->getArrayElementType();
          }
          if (!info.elemType) {
            info.elemType =
                state.getLLVMTypeForCodegenEntity(decl, loopDecl, nullptr);
          }
          info.offsetVal =
              evalLoopPropExpr(decl->getPropertyValue("offset"), i32Ty);
          if (!info.offsetVal) {
            info.offsetVal = state.Builder->getInt32(0);
          }
          info.strideVal =
              evalLoopPropExpr(decl->getPropertyValue("stride"), i32Ty);
          if (!info.strideVal) {
            info.strideVal = state.Builder->getInt32(1);
          }
          if (auto *ci = llvm::dyn_cast<llvm::ConstantInt>(info.strideVal)) {
            info.isUnitStride = (ci->getSExtValue() == 1);
          }

          // Resolve target array size in PreheaderBB
          llvm::Value *entitySizeVal = nullptr;
          auto szIt = state.NamedValues.find(info.targetEntityName + "_size");
          if (szIt != state.NamedValues.end() && szIt->second.first) {
            entitySizeVal = szIt->second.first;
            if (entitySizeVal->getType()->isPointerTy()) {
              entitySizeVal = state.Builder->CreateLoad(
                  i32Ty, entitySizeVal, info.targetEntityName + ".sz");
            }
            entitySizeVal = castToTarget(entitySizeVal, i32Ty);
          }
          if (!entitySizeVal) {
            if (auto targetDecl = ASTQuery::findDeclarationByName(
                    info.targetEntityName, loopScope, state.m_tree)) {
              if (targetDecl->getNodeType() == AST::ArrayDeclaration) {
                if (auto arrIdx = targetDecl->getArrayIndex()) {
                  if (arrIdx->index() &&
                      !arrIdx->index()->getChildren().empty()) {
                    entitySizeVal = evalLoopPropExpr(
                        arrIdx->index()->getChildren()[0], i32Ty);
                  }
                }
                if (!entitySizeVal) {
                  std::vector<LangError> errs;
                  int sz = ASTQuery::getEntityDeclaredSize(
                      targetDecl, loopScope, state.m_tree, &errs);
                  if (errs.empty() && sz > 0) {
                    entitySizeVal = state.Builder->getInt32(sz);
                  }
                }
              } else if (targetDecl->getEntityType() == "buffer") {
                auto spec =
                    BufferSpec::fromDeclaration(targetDecl, state.m_tree);
                int64_t bufSize =
                    spec.frameSize > 0 ? spec.frameSize : spec.capacity;
                if (bufSize > 0) {
                  entitySizeVal = state.Builder->getInt32(bufSize);
                }
              }
            }
          }
          if (entitySizeVal) {
            llvm::Value *rem = state.Builder->CreateSub(
                entitySizeVal, info.offsetVal, info.name + ".rem");
            llvm::Value *rawTrips = rem;
            if (!info.isUnitStride) {
              llvm::Value *strideMinus1 = state.Builder->CreateSub(
                  info.strideVal, state.Builder->getInt32(1));
              llvm::Value *num = state.Builder->CreateAdd(rem, strideMinus1);
              rawTrips = state.Builder->CreateSDiv(num, info.strideVal,
                                                   info.name + ".trips");
            }
            llvm::Value *posCond = state.Builder->CreateICmpSGT(
                rem, state.Builder->getInt32(0));
            info.tripCountVal = state.Builder->CreateSelect(
                posCond, rawTrips, state.Builder->getInt32(0),
                info.name + ".tripcount");
            if (!loopTripCount) {
              loopTripCount = info.tripCountVal;
            }
          }
          loopArrayIterators.push_back(std::move(info));
          continue;
        }
      }
      if (decl->getEntityType() == "sequence" ||
          decl->getEntityType() == "iterator") {
        LoopSequenceInfo seq;
        seq.name = decl->getName();
        seq.decl = decl;
        seq.valType = state.getLLVMType(decl);
        if (!seq.valType || seq.valType->isVoidTy()) {
          seq.valType = i32Ty;
        }
        if (auto doneProp = decl->getPropertyValue("done")) {
          if (doneProp->getNodeType() == AST::Entity) {
            seq.doneName = ASTQuery::getNodeName(doneProp);
          }
        }
        ASTNode fromNode = getPreferredProp(decl, "from", "default");
        ASTNode stepNode = getPreferredProp(decl, "step", "increment");
        ASTNode limitNode = decl->getPropertyValue("limit");
        seq.fromVal = evalLoopPropExpr(fromNode, seq.valType);
        if (!seq.fromVal) {
          seq.fromVal = seq.valType->isFloatingPointTy()
                            ? llvm::ConstantFP::get(seq.valType, 0.0)
                            : llvm::ConstantInt::get(seq.valType, 0, true);
        }
        seq.stepVal = evalLoopPropExpr(stepNode, seq.valType);
        if (!seq.stepVal) {
          seq.stepVal = seq.valType->isFloatingPointTy()
                            ? llvm::ConstantFP::get(seq.valType, 1.0)
                            : llvm::ConstantInt::get(seq.valType, 1, true);
        }
        seq.limitVal = evalLoopPropExpr(limitNode, seq.valType);
        if (seq.limitVal) {
          if (seq.valType->isIntegerTy()) {
            llvm::Value *fromI32 = castToTarget(seq.fromVal, i32Ty);
            llvm::Value *limitI32 = castToTarget(seq.limitVal, i32Ty);
            llvm::Value *stepI32 = castToTarget(seq.stepVal, i32Ty);
            if (auto *cStep = llvm::dyn_cast<llvm::ConstantInt>(stepI32)) {
              int64_t stepConst = cStep->getSExtValue();
              if (stepConst > 0) {
                llvm::Value *diff = state.Builder->CreateSub(
                    limitI32, fromI32, seq.name + ".diff");
                llvm::Value *rawTrips =
                    (stepConst == 1)
                        ? diff
                        : state.Builder->CreateSDiv(
                              state.Builder->CreateAdd(
                                  diff, state.Builder->getInt32(stepConst - 1)),
                              stepI32, seq.name + ".trips");
                llvm::Value *posCond = state.Builder->CreateICmpSGT(
                    diff, state.Builder->getInt32(0));
                seq.tripCountVal = state.Builder->CreateSelect(
                    posCond, rawTrips, state.Builder->getInt32(0),
                    seq.name + ".tripcount");
              } else if (stepConst < 0) {
                int64_t absStep = -stepConst;
                llvm::Value *diff = state.Builder->CreateSub(
                    fromI32, limitI32, seq.name + ".diff");
                llvm::Value *rawTrips =
                    (absStep == 1)
                        ? diff
                        : state.Builder->CreateSDiv(
                              state.Builder->CreateAdd(
                                  diff, state.Builder->getInt32(absStep - 1)),
                              state.Builder->getInt32(absStep),
                              seq.name + ".trips");
                llvm::Value *posCond = state.Builder->CreateICmpSGT(
                    diff, state.Builder->getInt32(0));
                seq.tripCountVal = state.Builder->CreateSelect(
                    posCond, rawTrips, state.Builder->getInt32(0),
                    seq.name + ".tripcount");
              } else {
                seq.tripCountVal = state.Builder->getInt32(0);
              }
            } else {
              llvm::Value *stepPos = state.Builder->CreateICmpSGT(
                  stepI32, state.Builder->getInt32(0));
              llvm::Value *absStep = state.Builder->CreateSelect(
                  stepPos, stepI32, state.Builder->CreateNeg(stepI32));
              llvm::Value *safeStep = state.Builder->CreateSelect(
                  state.Builder->CreateICmpEQ(absStep,
                                              state.Builder->getInt32(0)),
                  state.Builder->getInt32(1), absStep);
              llvm::Value *diff = state.Builder->CreateSelect(
                  stepPos, state.Builder->CreateSub(limitI32, fromI32),
                  state.Builder->CreateSub(fromI32, limitI32));
              llvm::Value *num = state.Builder->CreateAdd(
                  diff,
                  state.Builder->CreateSub(safeStep, state.Builder->getInt32(1)));
              llvm::Value *rawTrips = state.Builder->CreateSDiv(num, safeStep);
              llvm::Value *validCond = state.Builder->CreateAnd(
                  state.Builder->CreateICmpNE(stepI32,
                                              state.Builder->getInt32(0)),
                  state.Builder->CreateICmpSGT(diff,
                                               state.Builder->getInt32(0)));
              seq.tripCountVal = state.Builder->CreateSelect(
                  validCond, rawTrips, state.Builder->getInt32(0),
                  seq.name + ".tripcount");
            }
          } else if (seq.valType->isFloatingPointTy()) {
            llvm::Value *diff = state.Builder->CreateFSub(
                seq.limitVal, seq.fromVal, seq.name + ".fdiff");
            llvm::Value *div = state.Builder->CreateFDiv(
                diff, seq.stepVal, seq.name + ".fdiv");
            // A step of 0 or NaN, or a limit behind from, divides into
            // infinity, NaN or a negative count, and a count past Int turns
            // into poison in fptosi: no trips for the first three, and at
            // most 2^30 trips (exact in Float32 and Real) for the last
            llvm::Value *zeroF = llvm::ConstantFP::get(seq.valType, 0.0);
            llvm::Value *maxF =
                llvm::ConstantFP::get(seq.valType, 1073741824.0);
            llvm::Value *validDiv = state.Builder->CreateAnd(
                state.Builder->CreateFCmpOGT(div, zeroF),
                state.Builder->CreateFCmpONE(seq.stepVal, zeroF));
            div = state.Builder->CreateSelect(validDiv, div, zeroF,
                                              seq.name + ".fdiv_valid");
            div = state.Builder->CreateSelect(
                state.Builder->CreateFCmpOLT(div, maxF), div, maxF,
                seq.name + ".fdiv_clamped");
            llvm::Value *rawTrips =
                state.Builder->CreateFPToSI(div, i32Ty, seq.name + ".ftrips");
            llvm::Value *remCheck = state.Builder->CreateFCmpOGT(
                div, state.Builder->CreateSIToFP(rawTrips, seq.valType));
            rawTrips = state.Builder->CreateAdd(
                rawTrips,
                state.Builder->CreateZExt(remCheck, i32Ty));
            llvm::Value *posCond = state.Builder->CreateICmpSGT(
                rawTrips, state.Builder->getInt32(0));
            seq.tripCountVal = state.Builder->CreateSelect(
                posCond, rawTrips, state.Builder->getInt32(0),
                seq.name + ".tripcount");
          }
        }
        loopSequences.push_back(std::move(seq));
      }
    }

    if (!loopTripCount) {
      for (const auto &seq : loopSequences) {
        if (seq.tripCountVal) {
          loopTripCount = seq.tripCountVal;
          break;
        }
      }
    }

    // A loop that only its terminateWhen can stop gets a cap, so it ends even
    // when the switch never turns on. An iterator or a sequence with a limit
    // already bounds the loop, and a loop with neither runs once. A
    // maxIterations written out caps any loop.
    {
      ASTNode capNode =
          loopDecl ? loopDecl->getPropertyValue("maxIterations") : nullptr;
      bool capWritten = false;
      if (capNode && capNode->getNodeType() != AST::None) {
        for (const auto &property : loopDecl->getProperties()) {
          if (property && property->getName() == "maxIterations") {
            capWritten = !property->getCompilerProperty("defaultFilled");
            break;
          }
        }
      }
      if (capWritten || (!loopTripCount && !terminateWhenName.empty())) {
        if (capNode && capNode->getNodeType() == AST::Int &&
            std::static_pointer_cast<ValueNode>(capNode)->getIntValue() < 1) {
          LOG_ERROR() << "maxIterations of loop '" << P.getName()
                      << "' must be at least 1" << std::endl;
          ++state.compileErrors;
        }
        loopIterationCap = evalLoopPropExpr(capNode, i32Ty);
        if (!loopIterationCap) {
          // The schema (_Loop) gives maxIterations its default; a tree whose
          // defaults were never filled in still gets one
          loopIterationCap = state.Builder->getInt32(kDefaultMaxIterations);
        }
      }
    }

    if (!terminateWhenName.empty() || loopTripCount || loopIterationCap) {
      LoopAfterBB =
          llvm::BasicBlock::Create(*state.TheContext, "afterloop", TheFunction);
    }

    // Emit zero-trip guard in PreheaderBB if trip count is known/computed
    if (loopTripCount) {
      llvm::BasicBlock *LoopStartBB = llvm::BasicBlock::Create(
          *state.TheContext, "loop.preheader", TheFunction);
      llvm::Value *hasTrips = state.Builder->CreateICmpSGT(
          loopTripCount, state.Builder->getInt32(0), "loop.has_trips");
      state.Builder->CreateCondBr(hasTrips, LoopStartBB, LoopAfterBB);
      state.Builder->SetInsertPoint(LoopStartBB);
      PreheaderBB = LoopStartBB;
    }

    // Insert an explicit fall through from the current block to the LoopBB.
    state.Builder->CreateBr(LoopBB);
    // Start insertion in LoopBB.
    state.Builder->SetInsertPoint(LoopBB);
    { // Define all PHI nodes at the top of LoopBB before any non-PHI instructions
      if (!loopArrayIterators.empty() || !loopSequences.empty() ||
          loopTripCount || loopIterationCap) {
        loopIndexPHI = state.Builder->CreatePHI(i32Ty, 2, "loop.idx");
        loopIndexPHI->addIncoming(state.Builder->getInt32(0), PreheaderBB);
      }

      for (auto &seq : loopSequences) {
        llvm::PHINode *seqPhi =
            state.Builder->CreatePHI(seq.valType, 2, seq.name);
        seqPhi->addIncoming(seq.fromVal, PreheaderBB);
        seq.phiNode = seqPhi;
        OldVals[seq.name] = state.NamedValues.count(seq.name)
                                ? state.NamedValues[seq.name].first
                                : nullptr;
        state.NamedValues[seq.name] = {seqPhi, seq.valType};
      }

      for (const auto &decl : internalVariables) {
        if (!decl || decl->getNodeType() == AST::ArrayDeclaration ||
            decl->getEntityType() == "iterator" ||
            decl->getEntityType() == "sequence") {
          continue;
        }
        llvm::Type *type = nullptr;
        llvm::Value *defaultValue = nullptr;
        if (decl->getEntityType() == "signal") {
          auto defaultNode = decl->getPropertyValue("default");
          if (!defaultNode) {
            LOG_ERROR() << decl->getRelativeFilename() << ":" << decl->getLine()
                        << ": signal " << decl->getName() << " of "
                        << P.getName() << " has no default" << std::endl;
            continue;
          }
          auto typeNode = decl->getPropertyValue("type");
          if (typeNode && typeNode->getNodeType() == AST::Entity) {
            auto typeBlockName =
                std::static_pointer_cast<EntityNode>(typeNode)->getName();
            if (state.typesMap.find(typeBlockName) != state.typesMap.end()) {
              type = state.typesMap[typeBlockName];
            } else {
              LOG_ERROR() << "Unknown type " << typeBlockName << std::endl;
            }
            auto typeInfo = state.getDataTypeInfo(typeBlockName);
            if (typeInfo.isFloat()) {
              double val =
                  std::static_pointer_cast<ValueNode>(defaultNode)->toReal();
              defaultValue = llvm::ConstantFP::get(type, val);
            } else if (typeInfo.isInteger()) {
              if (defaultNode->getNodeType() == AST::Int) {
                int64_t val = std::static_pointer_cast<ValueNode>(defaultNode)
                                  ->getIntValue();
                defaultValue = llvm::ConstantInt::get(
                    type, static_cast<uint64_t>(val), typeInfo.isSigned);
              } else if (defaultNode->getNodeType() == AST::Real) {
                double val = std::static_pointer_cast<ValueNode>(defaultNode)
                                 ->getRealValue();
                defaultValue = llvm::ConstantInt::get(
                    type, static_cast<uint64_t>(static_cast<int64_t>(val)),
                    typeInfo.isSigned);
              } else {
                type = state.realType();
                defaultValue = llvm::ConstantFP::get(type, 0.0);
              }
            }
          }
          if (!type || !defaultValue) {
            type = state.getLLVMTypeForCodegenEntity(decl, loopDecl, nullptr);
            if (!type || type->isVoidTy()) {
              type = state.realType();
            }
            double val =
                (defaultNode->getNodeType() == AST::Int ||
                 defaultNode->getNodeType() == AST::Real)
                    ? std::static_pointer_cast<ValueNode>(defaultNode)->toReal()
                    : 0.0;
            defaultValue =
                type->isFloatingPointTy()
                    ? static_cast<llvm::Value *>(llvm::ConstantFP::get(type, val))
                    : static_cast<llvm::Value *>(llvm::ConstantInt::get(
                          type, static_cast<int64_t>(val), true));
          }
        } else if (decl->getEntityType() == "switch" ||
                   decl->getEntityType() == "trigger") {
          type = state.typesMap[DataTypes::Switch];
          auto defaultNode = decl->getPropertyValue("default");
          if (defaultNode && defaultNode->getNodeType() == AST::Switch) {
            bool val = std::static_pointer_cast<ValueNode>(defaultNode)
                           ->getSwitchValue();
            defaultValue = llvm::ConstantInt::get(
                llvm::Type::getInt1Ty(*state.TheContext),
                llvm::APInt(1, val ? 1 : 0));
          } else {
            defaultValue = llvm::ConstantInt::get(
                llvm::Type::getInt1Ty(*state.TheContext), llvm::APInt(1, 0));
          }
        } else {
          LOG_ERROR() << "Invalid declaration for entity '" << decl->getName()
                      << "' . Ignoring" << std::endl;
          continue;
        }
        std::string VarName = decl->getName();
        llvm::PHINode *Variable = state.Builder->CreatePHI(type, 2, VarName);
        Variable->addIncoming(defaultValue, PreheaderBB);

        PHIVariables[VarName] = Variable;
        OldVals[VarName] = state.NamedValues.count(VarName)
                               ? state.NamedValues[VarName].first
                               : nullptr;
        state.NamedValues[VarName] = {Variable, type};

        if (state.debugEmitter && subprogram && decl) {
          ElementContext ctx;
          ctx.kind = ElementContext::Kind::Generator;
          ctx.varName = VarName;
          ctx.currentVal = Variable;
          state.debugEmitter->pushElementContext(ctx);
          state.debugEmitter->emitElementContextVariable(
              *state.Builder, decl->getRelativeFilename(),
              decl->getAbsoluteFilename(), decl->getLine(), decl->getColumn());
        }
      }

      // After all PHI nodes are created in LoopBB, compute element pointers for
      // array-bound iterators
      for (auto &it : loopArrayIterators) {
        if (!it.basePtr || !it.elemType || !loopIndexPHI)
          continue;
        llvm::Value *scaledIdx =
            it.isUnitStride
                ? static_cast<llvm::Value *>(loopIndexPHI)
                : state.Builder->CreateMul(loopIndexPHI, it.strideVal,
                                           it.name + ".scaled");
        bool zeroOff = false;
        if (auto *ci = llvm::dyn_cast<llvm::ConstantInt>(it.offsetVal)) {
          zeroOff = (ci->getSExtValue() == 0);
        }
        llvm::Value *elemIdx =
            zeroOff ? scaledIdx
                    : state.Builder->CreateAdd(it.offsetVal, scaledIdx,
                                               it.name + ".idx");
        llvm::Value *elemPtr = state.Builder->CreateInBoundsGEP(
            it.elemType, it.basePtr, elemIdx, it.name + ".ptr");
        OldVals[it.name] = state.NamedValues.count(it.name)
                               ? state.NamedValues[it.name].first
                               : nullptr;
        state.NamedValues[it.name] = {elemPtr, it.elemType};
      }
    }
  } else {
    allocateInternalVariables(state, TheFunction);
  }

  // A terminateWhen switch ends the callable as soon as a statement turns it
  // on: a reaction returns, and a loop leaves without finishing the iteration.
  // Loop variables only need values on the back edge, so leaving from the
  // middle of the body keeps the loop's PHI nodes valid.
  if (!terminateWhenName.empty()) {
    if (callType == CallableType::Loop) {
      if (!LoopAfterBB) {
        LoopAfterBB = llvm::BasicBlock::Create(*state.TheContext, "afterloop",
                                               TheFunction);
      }
    } else {
      ReactionExitBB = llvm::BasicBlock::Create(
          *state.TheContext, TheFunction->getName() + ".exit", TheFunction);
    }
  }
  llvm::BasicBlock *TerminateBB = LoopAfterBB ? LoopAfterBB : ReactionExitBB;

  // This function's own scratch for string results (see takeScratch)
  const StrideCompiler::ScratchFrame outerScratch = state.scratch;
  state.scratch = {};

  // Generate the function body
  for (size_t statementIndex = 0; statementIndex < Body.size();
       ++statementIndex) {
    const auto &statement = Body[statementIndex];
    if (!statement) {
      state.scratch = outerScratch;
      state.statusPtr = prevStatusPtr;
      state.statusLogPtr = prevStatusLogPtr;
      state.statusCountPtr = prevStatusCountPtr;
      return nullptr;
    }
    if (statement->startsStream) {
      state.scratch.offset = 0; // earlier streams' results are done with
    }
    if (state.debugEmitter && subprogram && statement->getLine() > 0) {
      state.debugEmitter->emitLocation(*state.Builder, statement->getLine(),
                                       statement->getColumn(), subprogram);
    }
    if (statement->getLine() > 0) {
      state.currentStatement = statement->locationText();
    }
    auto [RetVal, retType] = statement->codegen(state);

    // The end-of-iteration check already covers a loop's last statement.
    bool isLastLoopStatement =
        LoopAfterBB && statementIndex + 1 == Body.size();
    if (TerminateBB && !isLastLoopStatement &&
        statement->writesTo(terminateWhenName)) {
      if (!state.Builder->GetInsertBlock()->getTerminator()) {
        llvm::Value *condVal = nullptr;
        if (state.NamedValues.find(terminateWhenName) !=
            state.NamedValues.end()) {
          condVal = state.NamedValues[terminateWhenName].first;
          if (condVal->getType()->isPointerTy()) {
            auto elemType =
                state.NamedValues[terminateWhenName].second.has_value()
                    ? state.NamedValues[terminateWhenName].second.value()
                    : llvm::Type::getInt1Ty(*state.TheContext);
            condVal = state.Builder->CreateLoad(elemType, condVal, "term_cond");
          }
        } else if (state.globalExists(terminateWhenName)) {
          auto global = state.getGlobal(terminateWhenName);
          auto elemType = global.second.has_value()
                              ? global.second.value()
                              : llvm::Type::getInt1Ty(*state.TheContext);
          condVal =
              state.Builder->CreateLoad(elemType, global.first, "term_cond");
        }
        if (condVal) {
          if (condVal->getType()->isIntegerTy() &&
              !condVal->getType()->isIntegerTy(1)) {
            condVal = state.Builder->CreateICmpNE(
                condVal, llvm::ConstantInt::get(condVal->getType(), 0),
                "term_bool");
          } else if (condVal->getType()->isFloatingPointTy()) {
            condVal = state.Builder->CreateFCmpONE(
                condVal, llvm::ConstantFP::get(condVal->getType(), 0.0),
                "term_bool");
          }
          llvm::BasicBlock *ContBB = llvm::BasicBlock::Create(
              *state.TheContext, TheFunction->getName() + ".cont", TheFunction);
          state.Builder->CreateCondBr(condVal, TerminateBB, ContBB);
          state.Builder->SetInsertPoint(ContBB);
        }
      }
    }
  }

  // Post Body
  if (callType == CallableType::Loop) {
    llvm::Value *nextLoopIdx = nullptr;
    if (loopIndexPHI) {
      nextLoopIdx = state.Builder->CreateAdd(
          loopIndexPHI, state.Builder->getInt32(1), "loop.next_idx");
    }

    std::vector<std::pair<llvm::PHINode *, llvm::Value *>> nextSeqVals;
    for (auto &seq : loopSequences) {
      if (seq.phiNode && seq.stepVal) {
        llvm::Value *nextVal =
            seq.valType->isFloatingPointTy()
                ? state.Builder->CreateFAdd(seq.phiNode, seq.stepVal,
                                            seq.name + ".next")
                : state.Builder->CreateAdd(seq.phiNode, seq.stepVal,
                                           seq.name + ".next");
        nextSeqVals.push_back({seq.phiNode, nextVal});
      }
    }

    llvm::Value *reachedLimit = nullptr;
    if (loopTripCount && nextLoopIdx) {
      reachedLimit = state.Builder->CreateICmpSGE(
          nextLoopIdx, loopTripCount, "loop.reached_limit");
    }

    auto updateDoneSignal = [&](const std::string &doneName) {
      if (doneName.empty() || !reachedLimit)
        return;
      auto dIt = state.NamedValues.find(doneName);
      if (dIt != state.NamedValues.end()) {
        if (dIt->second.first && dIt->second.first->getType()->isPointerTy()) {
          state.Builder->CreateStore(reachedLimit, dIt->second.first);
        } else {
          state.NamedValues[doneName] = {
              reachedLimit, llvm::Type::getInt1Ty(*state.TheContext)};
        }
      } else if (state.globalExists(doneName)) {
        auto global = state.getGlobal(doneName);
        state.Builder->CreateStore(reachedLimit, global.first);
      }
    };
    for (const auto &it : loopArrayIterators) {
      updateDoneSignal(it.doneName);
    }
    for (const auto &seq : loopSequences) {
      updateDoneSignal(seq.doneName);
    }

    llvm::Value *EndCond = nullptr;
    if (terminateWhenName.size() > 0) {
      if (state.NamedValues.find(terminateWhenName) !=
          state.NamedValues.end()) {
        EndCond = state.NamedValues[terminateWhenName].first;
        if (EndCond && EndCond->getType()->isPointerTy()) {
          auto elemType =
              state.NamedValues[terminateWhenName].second.has_value()
                  ? state.NamedValues[terminateWhenName].second.value()
                  : llvm::Type::getInt1Ty(*state.TheContext);
          EndCond = state.Builder->CreateLoad(elemType, EndCond, "term_cond");
        }
      } else if (state.globalExists(terminateWhenName)) {
        auto global = state.getGlobal(terminateWhenName);
        auto elemType = global.second.has_value()
                            ? global.second.value()
                            : llvm::Type::getInt1Ty(*state.TheContext);
        EndCond =
            state.Builder->CreateLoad(elemType, global.first, "term_cond");
      }
      if (EndCond) {
        if (EndCond->getType()->isIntegerTy() &&
            !EndCond->getType()->isIntegerTy(1)) {
          EndCond = state.Builder->CreateICmpNE(
              EndCond, llvm::ConstantInt::get(EndCond->getType(), 0),
              "term_bool");
        } else if (EndCond->getType()->isFloatingPointTy()) {
          EndCond = state.Builder->CreateFCmpONE(
              EndCond, llvm::ConstantFP::get(EndCond->getType(), 0.0),
              "term_bool");
        }
      } else {
        LOG_ERROR() << "terminateWhen variable '" << terminateWhenName
                    << "' not found in loop NamedValues or globals"
                    << std::endl;
      }
    }
    if (reachedLimit) {
      EndCond = EndCond ? state.Builder->CreateOr(EndCond, reachedLimit,
                                                  "loop.end_cond")
                        : reachedLimit;
    }
    if (!EndCond) {
      EndCond = llvm::ConstantInt::getTrue(*state.TheContext);
    }

    // Create the "after loop" block and insert it.
    llvm::BasicBlock *LoopEndBB = state.Builder->GetInsertBlock();
    llvm::BasicBlock *AfterBB = LoopAfterBB;
    if (AfterBB) {
      AfterBB->moveAfter(LoopEndBB);
    } else {
      AfterBB =
          llvm::BasicBlock::Create(*state.TheContext, "afterloop", TheFunction);
    }

    // Insert the conditional branch into the end of LoopEndBB. With a cap, a
    // loop that did not end checks the cap before going round again: running
    // into it leaves through loop.limit, which reports the status. Ending on
    // the last allowed iteration is a normal end.
    llvm::BasicBlock *BackedgeBB = LoopEndBB;
    llvm::BranchInst *backedgeBr = nullptr;
    if (loopIterationCap && nextLoopIdx) {
      llvm::BasicBlock *CapCheckBB = llvm::BasicBlock::Create(
          *state.TheContext, "loop.cap_check", TheFunction, AfterBB);
      llvm::BasicBlock *LimitBB = llvm::BasicBlock::Create(
          *state.TheContext, "loop.limit", TheFunction, AfterBB);
      state.Builder->CreateCondBr(EndCond, AfterBB, CapCheckBB);
      state.Builder->SetInsertPoint(CapCheckBB);
      llvm::Value *capReached = state.Builder->CreateICmpSGE(
          nextLoopIdx, loopIterationCap, "loop.cap_reached");
      backedgeBr = state.Builder->CreateCondBr(capReached, LimitBB, LoopBB);
      BackedgeBB = CapCheckBB;
      state.Builder->SetInsertPoint(LimitBB);
      state.recordStatus(
          state.Builder->getInt8(STRIDE_STATUS_ITERATION_LIMIT));
      state.Builder->CreateBr(AfterBB);
    } else {
      backedgeBr = state.Builder->CreateCondBr(EndCond, AfterBB, LoopBB);
    }

    // Attach SIMD loop vectorization metadata when all array iterators are unit-stride
    bool allUnitStride = !loopArrayIterators.empty();
    for (const auto &it : loopArrayIterators) {
      if (!it.isUnitStride) {
        allUnitStride = false;
        break;
      }
    }
    if (allUnitStride) {
      llvm::LLVMContext &ctx = *state.TheContext;
      llvm::Metadata *enableArgs[] = {
          llvm::MDString::get(ctx, "llvm.loop.vectorize.enable"),
          llvm::ConstantAsMetadata::get(
              llvm::ConstantInt::get(llvm::Type::getInt1Ty(ctx), 1))};
      llvm::MDNode *enableNode = llvm::MDNode::get(ctx, enableArgs);
      llvm::Metadata *loopArgs[] = {nullptr, enableNode};
      llvm::MDNode *loopId = llvm::MDNode::getDistinct(ctx, loopArgs);
      loopId->replaceOperandWith(0, loopId);
      backedgeBr->setMetadata(llvm::LLVMContext::MD_loop, loopId);
    }

    // Any new code will be inserted in AfterBB.
    state.Builder->SetInsertPoint(AfterBB);
    // Every way out of the loop (terminateWhen, the trip count, the cap)
    // arrives here: the onTermination trigger fires
    if (!onTerminationName.empty()) {
      llvm::Value *target = nullptr;
      llvm::Type *targetTy = llvm::Type::getInt1Ty(*state.TheContext);
      auto named = state.NamedValues.find(onTerminationName);
      if (named != state.NamedValues.end() &&
          named->second.first->getType()->isPointerTy()) {
        target = named->second.first;
        targetTy = named->second.second.value_or(targetTy);
      } else if (state.globalExists(onTerminationName)) {
        auto global = state.getGlobal(onTerminationName);
        target = global.first;
        targetTy = global.second.value_or(targetTy);
      }
      if (target) {
        state.Builder->CreateStore(llvm::ConstantInt::get(targetTy, 1), target);
      } else {
        LOG_ERROR() << "onTermination: '" << onTerminationName
                    << "' is not a trigger this loop can write" << std::endl;
        ++state.compileErrors;
      }
    }
    if (loopIndexPHI && nextLoopIdx) {
      loopIndexPHI->addIncoming(nextLoopIdx, BackedgeBB);
    }
    for (const auto &[phiNode, nextVal] : nextSeqVals) {
      phiNode->addIncoming(nextVal, BackedgeBB);
    }
    for (const auto &oldVal : OldVals) {
      auto phiIt = PHIVariables.find(oldVal.first);
      if (phiIt != PHIVariables.end()) {
        phiIt->second->addIncoming(
            state.NamedValues[oldVal.first].first, BackedgeBB);
        if (state.debugEmitter && subprogram) {
          state.debugEmitter->popElementContext();
        }
      }
      // Restore the unshadowed variable.
      if (oldVal.second)
        state.NamedValues[oldVal.first] = {oldVal.second, std::nullopt};
      else
        state.NamedValues.erase(oldVal.first);
    }
  }

  if (ReactionExitBB) {
    if (!state.Builder->GetInsertBlock()->getTerminator()) {
      state.Builder->CreateBr(ReactionExitBB);
    }
    state.Builder->SetInsertPoint(ReactionExitBB);
  }

  // The callable's gathered status (stride_status.h); 0 for a domain
  // function, whose statuses are in its word
  llvm::Value *outVal =
      llvm::ConstantInt::get(state.Builder->getInt32Ty(), 0, true);
  if (calleeStatus) {
    outVal = state.Builder->CreateZExt(
        state.Builder->CreateLoad(state.Builder->getInt8Ty(), calleeStatus,
                                  "callable_status"),
        state.Builder->getInt32Ty());
  }
  state.Builder->CreateRet(outVal);
  state.finishScratch();
  state.scratch = outerScratch;
  state.statusPtr = prevStatusPtr;
  state.statusLogPtr = prevStatusLogPtr;
  state.statusCountPtr = prevStatusCountPtr;
  state.currentFunctionStatePtr = prevFunctionStatePtr;
  state.currentFunctionStateInfo = prevFunctionStateInfo;
  // Validate the generated code, checking for consistency.
  {
    std::string verifyErrors;
    llvm::raw_string_ostream verifyStream(verifyErrors);
    if (llvm::verifyFunction(*TheFunction, &verifyStream)) {
      LOG_ERROR() << "Invalid IR generated for " << TheFunction->getName().str()
                  << ": " << verifyStream.str() << std::endl;
      ++state.compileErrors; // LLVM can crash on it, or compile it wrongly
    }
  }
  if (Logger::isDebugEnabled()) {
    std::string s;
    llvm::raw_string_ostream rso(s);
    TheFunction->print(rso);
    LOG_DEBUG() << rso.str() << "\n";
  }
  if (state.debugEmitter && subprogram) {
    state.debugEmitter->popScope();
  }
  return TheFunction;
}

std::vector<PrototypeArg> PrototypeAST::getExternalArgs() const {
  return ExternalArgs;
}

std::vector<PrototypeArg> PrototypeAST::getInternalArgs() const {
  return InternalPersistentArgs;
}

std::vector<PrototypeArg> PrototypeAST::getUsedMemberAccesses() const {
  return UsedPortProperties;
}

llvm::Function *PrototypeAST::codegen(StrideCompiler &state) {
  // Make the function type:  double(double,double) etc.

  LOG_DEBUG() << "codegen prototype " << Name << " ("
              << callableTypeName(callType) << ")" << std::endl;
  std::vector<llvm::Type *> ProtoArguments;
  if (callType == CallableType::DomainFunction &&
      state.hasConfiguration(StrideConfig::PACK_DOMAIN_FUNCTION_EXTERNAL)) {
    auto structType =
        llvm::StructType::create(*state.TheContext, "DomainInStructType");
    std::vector<llvm::Type *> elements;
    for (const auto &arg : ExternalArgs) {
      elements.push_back(llvm::PointerType::get(arg.llvmType, 0));
      //      auto out = state.Builder->CreateGEP(ptr, idxList, name);
      //      state.Builder->CreateLoad(arg.llvmType, out, arg.name);
    }
    structType->setBody(elements);

    //    ExternalArgs.push_back(
    //        PrototypeArg{"DomainArgs", llvm::PointerType::get(structType,
    //        0)});
    ProtoArguments.emplace_back(llvm::PointerType::get(*state.TheContext, 0));
  } else {
    for (const auto &arg : OutArgs) {
      ProtoArguments.emplace_back(llvm::PointerType::get(*state.TheContext, 0));
    }
    for (const auto &arg : InArgs) {
      ProtoArguments.emplace_back(llvm::PointerType::get(*state.TheContext, 0));
    }
    for (const auto &arg : PropertyArgs) {
      ProtoArguments.emplace_back(llvm::PointerType::get(*state.TheContext, 0));
    }
    for (const auto &arg : InternalPersistentArgs) {
      ProtoArguments.emplace_back(llvm::PointerType::get(*state.TheContext, 0));
    }
    for (const auto &arg : ExternalArgs) {
      ProtoArguments.emplace_back(llvm::PointerType::get(*state.TheContext, 0));
    }
    for (const auto &arg : UsedPortProperties) {
      ProtoArguments.emplace_back(arg.llvmType);
    }
  }

  llvm::FunctionType *FT = llvm::FunctionType::get(
      llvm::Type::getInt32Ty(*state.TheContext), ProtoArguments, false);

  llvm::Function *F = llvm::Function::Create(
      FT, llvm::Function::ExternalLinkage, Name, state.TheModule.get());

  // Set names for all arguments.
  unsigned Idx = 0;
  for (auto &Arg : F->args()) {
    if (callType == CallableType::DomainFunction &&
        state.hasConfiguration(StrideConfig::PACK_DOMAIN_FUNCTION_EXTERNAL)) {
      Arg.setName("DomainPackedArgs");
    } else if (Idx < OutArgs.size()) {
      Arg.setName(OutArgs[Idx].name);
    } else if (Idx < (OutArgs.size() + InArgs.size())) {
      Arg.setName(InArgs[Idx - OutArgs.size()].name);
    } else if (Idx < (OutArgs.size() + InArgs.size() + PropertyArgs.size())) {
      Arg.setName(PropertyArgs[Idx - OutArgs.size() - InArgs.size()].name);
    } else if (Idx < (OutArgs.size() + InArgs.size() + PropertyArgs.size() +
                      InternalPersistentArgs.size())) {
      Arg.setName(InternalPersistentArgs[Idx - (OutArgs.size() + InArgs.size() +
                                                PropertyArgs.size())]
                      .name);
    } else if (Idx < (OutArgs.size() + InArgs.size() + PropertyArgs.size() +
                      InternalPersistentArgs.size() + ExternalArgs.size())) {
      Arg.setName(ExternalArgs[Idx - (OutArgs.size() + InArgs.size() +
                                      PropertyArgs.size() +
                                      InternalPersistentArgs.size())]
                      .name);
    } else {
      Arg.setName(UsedPortProperties[Idx - (OutArgs.size() + InArgs.size() +
                                            PropertyArgs.size() +
                                            InternalPersistentArgs.size() +
                                            ExternalArgs.size())]
                      .name);
    }
    Idx++;
  }
  return F;
}

char PrototypeAST::getOperatorName() const {
  assert(isUnaryOp() || isBinaryOp());
  return Name[Name.size() - 1];
}

std::vector<const PrototypeArg *> PrototypeAST::getUsedArgs() const {
  std::vector<const PrototypeArg *> used;
  for (const auto *args : {&OutArgs, &InArgs, &PropertyArgs,
                           &InternalPersistentArgs, &ExternalArgs,
                           &UsedPortProperties}) {
    for (const auto &arg : *args) {
      used.push_back(&arg);
    }
  }
  return used;
}

std::vector<llvm::Type *> PrototypeAST::getUsedArgsTypes() const {
  std::vector<llvm::Type *> types;
  for (const auto *arg : getUsedArgs()) {
    const bool isSizedArray =
        arg->arraySize > 0 && arg->llvmType && !arg->llvmType->isArrayTy();
    types.push_back(isSizedArray
                        ? llvm::ArrayType::get(arg->llvmType, arg->arraySize)
                        : arg->llvmType);
  }
  return types;
}

llvm::Value *func(llvm::Value *value, std::optional<llvm::Type *> type,
                  llvm::Argument *arg, StrideCompiler &state) {
  llvm::Value *ArgsV = value;
  if (value->getType()->isPointerTy() && !arg->getType()->isPointerTy()) {
    if (!type.has_value()) {
      return state.LogErrorV(
          ("Type not provided for pointer: " + std::string(value->getName()))
              .c_str());
    }
    ArgsV = state.Builder->CreateLoad(type.value(), value, "");
  }
  if (!value->getType()->isPointerTy() && arg->getType()->isPointerTy()) {
    llvm::Type *allocTy = value->getType();
    if (!allocTy || allocTy->isVoidTy()) {
      allocTy = state.realType();
    }
    llvm::Function *TheFunction = state.Builder->GetInsertBlock()->getParent();
    ArgsV = state.CreateEntryBlockAlloca(TheFunction, "LiteralValTemp", allocTy);
    state.Builder->CreateStore(value, ArgsV);
  }
  //    value->print(llvm::outs());
  //    arg->print(llvm::outs());
  //    ArgsV->print(llvm::outs());
  //    ArgsV->getType()->print(llvm::outs());
  //    llvm::outs() << "\n";
  return ArgsV;
};

// Converts a numeric value to another numeric type. Other values are
// returned unchanged.
static llvm::Value *convertScalar(StrideCompiler &state, llvm::Value *value,
                                  llvm::Type *toType) {
  llvm::Type *fromType = value->getType();
  if (fromType == toType) {
    return value;
  }
  auto &B = *state.Builder;
  if (fromType->isIntegerTy() && toType->isIntegerTy()) {
    if (toType->isIntegerTy(1)) {
      return B.CreateICmpNE(value, llvm::ConstantInt::get(fromType, 0),
                            "to_switch");
    }
    // Switches are unsigned 0/1, other integers are signed.
    return B.CreateIntCast(value, toType, !fromType->isIntegerTy(1),
                           "int_cast");
  }
  if (fromType->isIntegerTy() && toType->isFloatingPointTy()) {
    return fromType->isIntegerTy(1) ? B.CreateUIToFP(value, toType, "to_fp")
                                    : B.CreateSIToFP(value, toType, "to_fp");
  }
  if (fromType->isFloatingPointTy() && toType->isIntegerTy()) {
    if (toType->isIntegerTy(1)) {
      return B.CreateFCmpONE(value, llvm::ConstantFP::get(fromType, 0.0),
                             "to_switch");
    }
    return B.CreateFPToSI(value, toType, "to_int");
  }
  if (fromType->isFloatingPointTy() && toType->isFloatingPointTy()) {
    return B.CreateFPCast(value, toType, "fp_cast");
  }
  return value;
}

// Reports a call argument whose scalar type differs from the callee's
// parameter. The callee reads and writes through the pointer with its own
// type, so a mismatch reads garbage or writes past the caller's storage.
static bool checkArgumentType(const std::string &callee,
                              const PrototypeArg &param,
                              const std::optional<llvm::Type *> &argType) {
  if (!param.llvmType || !argType.has_value() || !argType.value()) {
    return true;
  }
  llvm::Type *expected = param.llvmType;
  llvm::Type *actual = argType.value();
  auto isScalar = [](llvm::Type *t) {
    return t->isIntegerTy() || t->isFloatingPointTy();
  };
  if (!isScalar(expected) || !isScalar(actual) || expected == actual) {
    return true;
  }
  std::string expectedText, actualText;
  llvm::raw_string_ostream expectedStream(expectedText);
  llvm::raw_string_ostream actualStream(actualText);
  expected->print(expectedStream);
  actual->print(actualStream);
  LOG_ERROR() << "Type mismatch calling " << callee << ": argument '"
              << param.name << "' expects " << expectedStream.str()
              << " but is " << actualStream.str() << std::endl;
  return false;
}

void processArgGroup(
    StrideCompiler &state,
    const std::vector<std::unique_ptr<ExprAST>> &ArgGroup,
    llvm::Function *CalleeF,
    std::vector<std::pair<llvm::Value *, std::optional<llvm::Type *>>>
        &CallArgs,
    bool isOutputGroup = false,
    std::vector<std::tuple<std::string, llvm::AllocaInst *, llvm::Type *>>
        *tempOuts = nullptr,
    const std::vector<llvm::Type *> *argTypes = nullptr) {
  for (unsigned i = 0, e = ArgGroup.size(); i != e; ++i) {
    size_t paramIdx = CallArgs.size();
    llvm::Argument *calleeArg =
        (paramIdx < CalleeF->arg_size()) ? CalleeF->getArg(paramIdx) : nullptr;

    if (isOutputGroup) {
      if (auto *varExpr = dynamic_cast<VariableExprAST *>(ArgGroup[i].get())) {
        std::string varName = varExpr->getName();
        if (state.NamedValues.find(varName) == state.NamedValues.end() &&
            !state.globalExists(varName)) {
          // Not an intermediate but a signal of the program that the module
          // can't use: the output would be dropped
          if (!state.currentModule.empty() && state.m_tree &&
              ASTQuery::findDeclarationByName(varName, {}, state.m_tree)) {
            state.unknownVariable(varName, varExpr->locationText());
          }
          llvm::Function *TheFunction =
              state.Builder->GetInsertBlock()->getParent();
          // Undeclared outputs are implicit intermediates between chained
          // calls. Use the callee's declared output type so e.g. a switch
          // output is not widened to i32 and stored over neighbouring state.
          llvm::Type *elemTy = llvm::Type::getInt32Ty(*state.TheContext);
          if (argTypes && i < argTypes->size() && (*argTypes)[i] &&
              !(*argTypes)[i]->isVoidTy()) {
            elemTy = (*argTypes)[i];
          }
          llvm::AllocaInst *tempAlloc = state.CreateEntryBlockAlloca(
              TheFunction, varName + "_tmp", elemTy);
          state.Builder->CreateStore(llvm::Constant::getNullValue(elemTy),
                                     tempAlloc);
          if (tempOuts) {
            tempOuts->push_back({varName, tempAlloc, elemTy});
          }
          CallArgs.push_back({tempAlloc, elemTy});
          continue;
        }
      }
    }

    auto [value, type] = ArgGroup[i]->codegen(state);

    if (isOutputGroup && !value) {
      llvm::Function *TheFunction =
          state.Builder->GetInsertBlock()->getParent();
      auto *varExpr = dynamic_cast<VariableExprAST *>(ArgGroup[i].get());
      std::string varName = varExpr ? varExpr->getName() : "call_tmp";
      llvm::Type *elemTy = type.has_value()
                               ? type.value()
                               : llvm::Type::getInt32Ty(*state.TheContext);
      llvm::AllocaInst *tempAlloc =
          state.CreateEntryBlockAlloca(TheFunction, varName + "_tmp", elemTy);
      state.Builder->CreateStore(llvm::Constant::getNullValue(elemTy),
                                 tempAlloc);
      if (tempOuts && varExpr) {
        tempOuts->push_back({varExpr->getName(), tempAlloc, elemTy});
      }
      CallArgs.push_back({tempAlloc, elemTy});
      continue;
    }

    if (!value) {
      LOG_ERROR() << ArgGroup[i]->locationText() << ": argument " << i
                  << " of the call to " << std::string(CalleeF->getName())
                  << " produced no value" << std::endl;
      ++state.compileErrors; // the call can't be built
      return;
    }

    if (value->getType()->isTokenTy()) {
      auto *list = dynamic_cast<ListExprAST *>(ArgGroup[i].get());
      assert(list);
      for (const auto &expr : list->elements()) {
        auto [val, elemType] = expr->codegen(state);
        if (!val) {
          LOG_ERROR() << expr->locationText()
                      << ": an element of the list passed to "
                      << std::string(CalleeF->getName())
                      << " produced no value" << std::endl;
          ++state.compileErrors; // the call can't be built
          return;
        }
        if (auto *varExpr = dynamic_cast<VariableExprAST *>(expr.get())) {
          auto indeces = varExpr->getIndices();
          if (!indeces.empty() && val->getType()->isPointerTy()) {
            llvm::Type *gepElemType = nullptr;
            val = state.createCheckedElementPtr(
                elemType.value_or(state.realType()), val, indeces,
                varExpr->getIndexDataType(), gepElemType, isOutputGroup,
                varExpr->getName());
            elemType = gepElemType;
          }
        }
        size_t currentIdx = CallArgs.size();
        llvm::Argument *currentArg = (currentIdx < CalleeF->arg_size())
                                         ? CalleeF->getArg(currentIdx)
                                         : nullptr;
        auto newArg = currentArg ? func(val, elemType, currentArg, state) : val;
        if (!newArg) {
          LOG_ERROR() << "Can't process argument: "
                      << std::string(value->getName()) << std::endl;
          ++state.compileErrors; // the call can't be built
          return;
        }
        CallArgs.push_back(
            std::pair<llvm::Value *, std::optional<llvm::Type *>>{
                std::move(newArg), elemType});
        if (currentArg && CallArgs.back().first->getType()->isPointerTy() &&
            !currentArg->getType()->isPointerTy()) {
          CallArgs.back() =
              std::pair<llvm::Value *, std::optional<llvm::Type *>>{
                  state.Builder->CreateLoad(
                      state.realType(),
                      CallArgs.back().first, ""),
                  std::nullopt};
        }
      }
    } else {
      llvm::Value *newArgVal = nullptr;
      if (auto varExpr = dynamic_cast<VariableExprAST *>(ArgGroup[i].get())) {
        auto indeces = varExpr->getIndices();
        if (indeces.size() > 0) {
          // FIXME support ranges
          if (!type.has_value()) {
            LOG_ERROR() << "No type for: " << std::string(value->getName())
                        << std::endl;
            return;
          }
          if (Logger::isDebugEnabled()) {
            std::string s;
            llvm::raw_string_ostream rso(s);
            type.value()->print(rso);
            LOG_DEBUG() << rso.str() << "\n";
          }
          llvm::Type *gepElemType = nullptr;
          value = state.createCheckedElementPtr(
              type.value(), value, indeces, varExpr->getIndexDataType(),
              gepElemType, isOutputGroup, varExpr->getName());
          // The pointer now addresses a single element, so later loads and
          // array grouping must use the element type, not the array type.
          type = gepElemType;
        }
        newArgVal = value;
      } else {
        newArgVal = (calleeArg && !calleeArg->getType()->isPointerTy())
                        ? func(value, type, calleeArg, state)
                        : value;
      }

      if (calleeArg && calleeArg->getType()->isPointerTy()) {
        llvm::Type *targetElemTy =
            (argTypes && i < argTypes->size() && (*argTypes)[i] &&
             !(*argTypes)[i]->isVoidTy())
                ? (*argTypes)[i]
                : (type.has_value() ? type.value() : nullptr);

        if (!newArgVal->getType()->isPointerTy()) {
          llvm::Function *TheFunction =
              state.Builder->GetInsertBlock()->getParent();
          auto *varExpr = dynamic_cast<VariableExprAST *>(ArgGroup[i].get());
          std::string varName = varExpr ? varExpr->getName() : "call_tmp";

          if (auto *arrTy = llvm::dyn_cast<llvm::ArrayType>(newArgVal->getType())) {
            llvm::Type *dstElemTy =
                (targetElemTy && !targetElemTy->isArrayTy())
                    ? targetElemTy
                    : arrTy->getElementType();
            llvm::Type *allocTy =
                (dstElemTy == arrTy->getElementType())
                    ? static_cast<llvm::Type *>(arrTy)
                    : llvm::ArrayType::get(dstElemTy, arrTy->getNumElements());
            llvm::AllocaInst *tempAlloc = state.CreateEntryBlockAlloca(
                TheFunction, varName + "_tmp", allocTy);
            if (isOutputGroup) {
              newArgVal = tempAlloc;
              if (tempOuts && varExpr) {
                tempOuts->push_back({varExpr->getName(), tempAlloc, allocTy});
              }
            } else if (dstElemTy == arrTy->getElementType()) {
              state.Builder->CreateStore(newArgVal, tempAlloc);
              newArgVal = tempAlloc;
            } else {
              for (uint64_t idx = 0; idx < arrTy->getNumElements(); ++idx) {
                llvm::Value *elem = state.Builder->CreateExtractValue(
                    newArgVal, static_cast<unsigned>(idx), "arr_elem");
                elem = convertScalar(state, elem, dstElemTy);
                llvm::Value *elemPtr = state.Builder->CreateInBoundsGEP(
                    allocTy, tempAlloc,
                    {state.Builder->getInt32(0),
                     state.Builder->getInt32(static_cast<uint32_t>(idx))},
                    "arr_elem_ptr");
                state.Builder->CreateStore(elem, elemPtr);
              }
              newArgVal = tempAlloc;
            }
            type = allocTy;
          } else {
            llvm::Type *elemTy =
                targetElemTy ? targetElemTy : newArgVal->getType();
            if (newArgVal->getType() != elemTy) {
              newArgVal = convertScalar(state, newArgVal, elemTy);
            }
            if (newArgVal->getType() != elemTy) {
              // Not convertible (a String where the callee takes a Real):
              // storing it would write past the temporary. The callee's
              // port entity is usually undeclared, so its type defaulted.
              std::string have;
              std::string want;
              llvm::raw_string_ostream haveStream(have);
              llvm::raw_string_ostream wantStream(want);
              newArgVal->getType()->print(haveStream);
              elemTy->print(wantStream);
              LOG_ERROR() << "Argument " << varName << " is a "
                          << haveStream.str() << " value, but the callee takes "
                          << wantStream.str()
                          << ": check the type of the callee's port entity"
                          << std::endl;
              ++state.compileErrors;
              elemTy = newArgVal->getType();
            }
            llvm::AllocaInst *tempAlloc = state.CreateEntryBlockAlloca(
                TheFunction, varName + "_tmp", elemTy);

            if (isOutputGroup) {
              newArgVal = tempAlloc;
              if (tempOuts && varExpr) {
                tempOuts->push_back({varExpr->getName(), tempAlloc, elemTy});
              }
            } else {
              state.Builder->CreateStore(newArgVal, tempAlloc);
              newArgVal = tempAlloc;
              if (tempOuts && varExpr && varExpr->getIndices().empty() &&
                  state.NamedValues.find(varExpr->getName()) !=
                      state.NamedValues.end()) {
                tempOuts->push_back({varExpr->getName(), tempAlloc, elemTy});
              }
            }
            type = elemTy;
          }
        } else if (!isOutputGroup && targetElemTy && type.has_value() &&
                   type.value() != targetElemTy &&
                   (type.value()->isIntegerTy() ||
                    type.value()->isFloatingPointTy()) &&
                   (targetElemTy->isIntegerTy() ||
                    targetElemTy->isFloatingPointTy())) {
          // A variable of another type than the callee takes (an Int passed
          // to a Real property): pass a converted copy, as literals are
          llvm::Function *TheFunction =
              state.Builder->GetInsertBlock()->getParent();
          auto *varExpr = dynamic_cast<VariableExprAST *>(ArgGroup[i].get());
          std::string varName = varExpr ? varExpr->getName() : "call_tmp";
          llvm::Value *loaded =
              state.Builder->CreateLoad(type.value(), newArgVal, varName);
          llvm::AllocaInst *tempAlloc = state.CreateEntryBlockAlloca(
              TheFunction, varName + "_conv", targetElemTy);
          state.Builder->CreateStore(convertScalar(state, loaded, targetElemTy),
                                     tempAlloc);
          newArgVal = tempAlloc;
          type = targetElemTy;
        }
      } else if (calleeArg && !calleeArg->getType()->isPointerTy() &&
                 newArgVal->getType()->isPointerTy()) {
        llvm::Type *loadTy = type.has_value()
                                 ? type.value()
                                 : state.pointerElementTypes[newArgVal];
        if (!loadTy)
          loadTy = state.realType();
        newArgVal = state.Builder->CreateLoad(loadTy, newArgVal, "");
      }

      if (!newArgVal) {
        LOG_ERROR() << "Can't process argument: "
                    << std::string(value->getName()) << std::endl;
        ++state.compileErrors; // the call can't be built
        return;
      }
      CallArgs.push_back({std::move(newArgVal), type});
    }
  }
}

// The most characters the String expression e can hold: a literal's length,
// a String variable's maxSize, or the default String size otherwise.
static uint64_t stringBound(StrideCompiler &state, const ExprAST *e) {
  if (auto *literal = dynamic_cast<const StringExprAST *>(e)) {
    return literal->getValue().size();
  }
  if (auto *var = dynamic_cast<const VariableExprAST *>(e)) {
    if (auto capacity = state.stringCapacity(var->getName())) {
      return *capacity;
    }
  }
  return StrideCompiler::kDefaultStringMaxSize;
}

// The most characters Format can print for the value e (before padding):
// an Int at most 11 ("-2147483648"), a Switch 5 ("false"), a Real 127 (the
// runtime's number buffer), a String its size. Unknown values are treated as
// the default String size, which is at least as large.
static uint64_t formatValueBound(StrideCompiler &state, const ExprAST *e) {
  constexpr uint64_t kInt = 11, kSwitch = 5, kReal = 127;
  if (dynamic_cast<const IntExprAST *>(e)) {
    return kInt;
  }
  if (dynamic_cast<const RealExprAST *>(e)) {
    return kReal;
  }
  if (dynamic_cast<const BoolExprAST *>(e)) {
    return kSwitch;
  }
  if (auto *var = dynamic_cast<const VariableExprAST *>(e)) {
    std::optional<llvm::Type *> type;
    auto it = state.NamedValues.find(var->getName());
    if (it != state.NamedValues.end()) {
      type = it->second.second;
    } else if (state.globalExists(var->getName())) {
      type = state.getGlobal(var->getName()).second;
    }
    if (type && *type) {
      llvm::Type *t = *type;
      if (t->isArrayTy()) {
        t = t->getArrayElementType();
      }
      if (t->isIntegerTy(1)) {
        return kSwitch;
      }
      if (t->isIntegerTy()) {
        return kInt;
      }
      if (t->isFloatingPointTy()) {
        return kReal;
      }
    }
  }
  return stringBound(state, e);
}

// The padding width of each placeholder in a Format template, in order
// ({:04d} is 4, {} is 0). The runtime pads to at most 64.
static std::vector<uint64_t> formatWidths(const std::string &text) {
  std::vector<uint64_t> widths;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '{' && i + 1 < text.size() && text[i + 1] == '{') {
      ++i;
      continue;
    }
    if (text[i] != '{') {
      continue;
    }
    size_t close = text.find('}', i + 1);
    if (close == std::string::npos) {
      break;
    }
    uint64_t width = 0;
    size_t j = i + 1;
    if (j < close && text[j] == ':') {
      ++j;
      if (j < close && text[j] == '0') {
        ++j;
      }
      while (j < close && text[j] >= '0' && text[j] <= '9') {
        width = std::min<uint64_t>(width * 10 + (text[j] - '0'), 64);
        ++j;
      }
    }
    widths.push_back(width);
    i = close;
  }
  return widths;
}

// The characters a Format template prints itself: everything outside its
// placeholders, with {{ and }} printing one brace each.
static uint64_t formatLiteralLength(const std::string &text) {
  uint64_t length = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    if ((text[i] == '{' || text[i] == '}') && i + 1 < text.size() &&
        text[i + 1] == text[i]) {
      ++length;
      ++i;
      continue;
    }
    if (text[i] == '{') {
      size_t close = text.find('}', i + 1);
      if (close == std::string::npos) {
        length += text.size() - i; // printed as it is
        break;
      }
      i = close;
      continue;
    }
    ++length;
  }
  return length;
}

StringResultBound strd::stringResultBound(
    StrideCompiler &state, const std::string &kind,
    const std::vector<std::unique_ptr<ExprAST>> &inputs,
    const std::vector<std::unique_ptr<ExprAST>> &properties,
    const std::vector<std::unique_ptr<ExprAST>> &outputs) {
  // Widest a formatted value gets: the runtime pads to at most 64
  constexpr uint64_t kFormatWidth = 64;
  std::optional<uint64_t> bound;
  if (kind == "sum") {
    uint64_t sum = 0;
    for (const auto &input : inputs) {
      sum += stringBound(state, input.get());
    }
    bound = sum;
  } else if (kind == "format" && !inputs.empty()) {
    // The template (its first input) plus, for each value, its widest text
    // or its placeholder's width. Without a literal template the widths
    // are unknown and the runtime's limit of 64 is assumed.
    const auto *templateLiteral =
        dynamic_cast<const StringExprAST *>(inputs[0].get());
    std::vector<uint64_t> widths;
    if (templateLiteral) {
      widths = formatWidths(templateLiteral->getValue());
    }
    uint64_t sum = templateLiteral
                       ? formatLiteralLength(templateLiteral->getValue())
                       : stringBound(state, inputs[0].get());
    for (size_t i = 1; i < inputs.size(); ++i) {
      uint64_t width = templateLiteral
                           ? (i - 1 < widths.size() ? widths[i - 1] : 0)
                           : kFormatWidth;
      sum += std::max(formatValueBound(state, inputs[i].get()), width);
    }
    for (const auto &property : properties) {
      sum += stringBound(state, property.get());
    }
    bound = sum;
  } else if (kind == "repeat" && inputs.size() >= 2) {
    if (auto *count = dynamic_cast<const IntExprAST *>(inputs[1].get())) {
      bound = stringBound(state, inputs[0].get()) *
              static_cast<uint64_t>(std::max<int64_t>(count->getValue(), 0));
    }
  }
  // A result stored straight into a String is cut off at its maxSize anyway
  StringResultBound result;
  result.bound = bound;
  if (!outputs.empty()) {
    if (auto *var = dynamic_cast<const VariableExprAST *>(outputs[0].get())) {
      result.destination = state.stringCapacity(var->getName());
    }
  }
  uint64_t bytes = bound ? *bound
                         : result.destination.value_or(
                               StrideCompiler::kDefaultStringMaxSize);
  if (result.destination) {
    bytes = std::min(bytes, *result.destination);
  }
  // Keep a runaway bound (Repeat of a large count) off the stack
  result.bytes = std::min<uint64_t>(bytes, 65535);
  return result;
}

void strd::reportStringResultBound(StrideCompiler &state,
                                   const StringResultBound &result,
                                   const std::string &callee,
                                   const std::string &destination,
                                   const std::string &file, int line,
                                   int column) {
  if (state.strict && (result.mayTruncate() || !result.bound)) {
    ++state.strictErrors;
    if (result.mayTruncate()) {
      LOG_ERROR() << file << ":" << line << ":" << column << ": " << callee
                  << " can make " << *result.bound << " characters; "
                  << destination << " holds " << *result.destination
                  << " (strict: a String may not be cut off)." << std::endl;
    } else {
      LOG_ERROR() << file << ":" << line << ":" << column << ": the size of "
                  << callee << "'s result is not known when compiling"
                  << " (strict: every String result must be bounded)."
                  << std::endl;
    }
    return;
  }
  if (result.mayTruncate()) {
    LOG_WARNING() << file << ":" << line << ":" << column << ": " << callee
                  << " can make " << *result.bound << " characters; "
                  << destination << " holds " << *result.destination
                  << ". Longer results are cut off (status Truncated)."
                  << std::endl;
  } else if (!result.bound) {
    LOG_INFO() << file << ":" << line << ":" << column << ": the size of "
               << callee << "'s result is not known when compiling; it is cut"
               << " off at " << result.bytes << " characters." << std::endl;
  }
}

// Creates the variable that carries the result of a call to the next call of
// its stream. Modules get theirs from processArgGroup, which passes its
// address; instructions and external calls store their result in it.
void createIntermediate(StrideCompiler &state,
                        const std::vector<std::unique_ptr<ExprAST>> &outArgs,
                        const std::vector<llvm::Type *> &outTypes) {
  auto *variable =
      outArgs.empty() ? nullptr
                      : dynamic_cast<VariableExprAST *>(outArgs[0].get());
  if (!variable || !variable->isIntermediate ||
      state.NamedValues.count(variable->getName()) > 0 ||
      state.globalExists(variable->getName())) {
    return;
  }
  llvm::Type *type =
      !outTypes.empty() && outTypes[0] && !outTypes[0]->isVoidTy()
          ? outTypes[0]
          : state.realType();
  llvm::AllocaInst *storage = state.CreateEntryBlockAlloca(
      state.Builder->GetInsertBlock()->getParent(), variable->getName(), type);
  state.Builder->CreateStore(llvm::Constant::getNullValue(type), storage);
  state.NamedValues[variable->getName()] = {storage, type};
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
CallExprAST::codegen(StrideCompiler &state) {
  // Look up the name in the global module table.
  llvm::Function *CalleeF = state.getFunctionInModule(Callee);
  if (!CalleeF) {
    return {state.LogErrorV(("Unknown function referenced: " + Callee).c_str()),
            std::nullopt};
  }
  LOG_DEBUG() << "codegen call " << std::string(CalleeF->getName()) << " ("
              << callableTypeName(callType) << ", instance "
              << (instanceName.empty() ? std::string("-") : instanceName)
              << ") at " << locationText() << std::endl;

  if (state.debugEmitter && state.debugEmitter->isInitialized() && m_line > 0) {
    state.debugEmitter->emitLocation(*state.Builder, m_line, m_column);
  }

  std::vector<std::pair<llvm::Value *, std::optional<llvm::Type *>>> CallArgs;
  std::vector<std::tuple<std::string, llvm::AllocaInst *, llvm::Type *>>
      tempOuts;
  llvm::AllocaInst *statusSlot = nullptr;
  bool provenSafe = false; // the result always fits: no status to record
  if (callType != CallableType::External) {
    processArgGroup(state, OutArgs, CalleeF, CallArgs, true, &tempOuts,
                    &OutArgsDataType);
  } else {
    createIntermediate(state, OutArgs, OutArgsDataType);
  }

  auto protoIt = state.FunctionProtos.find(Callee);

  // Destinations of a bundle written by a single array output
  // (Fill() >> Table[2:4]): the callee fills a temporary array, copied to
  // each of them after the call
  std::vector<std::pair<llvm::Value *, llvm::Type *>> scatterOuts;
  llvm::Type *scatterElemType = nullptr;
  llvm::Value *scatterBase = nullptr;
  if ((callType == CallableType::Module || callType == CallableType::Loop) &&
      protoIt != state.FunctionProtos.end() &&
      protoIt->second->getOutArgs().size() == 1 && CallArgs.size() > 1) {
    scatterElemType =
        (CallArgs[0].second.has_value() && CallArgs[0].second.value() &&
         !CallArgs[0].second.value()->isVoidTy())
            ? CallArgs[0].second.value()
            : llvm::Type::getInt32Ty(*state.TheContext);
    llvm::Function *TheFunction = state.Builder->GetInsertBlock()->getParent();
    llvm::ArrayType *arrayTy =
        llvm::ArrayType::get(scatterElemType, CallArgs.size());
    llvm::AllocaInst *arrayAlloc =
        state.CreateEntryBlockAlloca(TheFunction, "output_bundle", arrayTy);
    llvm::Value *zero = state.Builder->getInt32(0);
    scatterBase = state.Builder->CreateInBoundsGEP(arrayTy, arrayAlloc,
                                                   {zero, zero}, "output_base");
    for (const auto &[value, type] : CallArgs) {
      // Inner members of a range come as their value; write to where it is
      // loaded from
      llvm::Value *ptr = value;
      if (auto *load = llvm::dyn_cast_or_null<llvm::LoadInst>(value)) {
        ptr = load->getPointerOperand();
      }
      scatterOuts.push_back(
          {ptr, type.has_value() && type.value() ? type.value()
                                                 : scatterElemType});
    }
    CallArgs.clear();
    CallArgs.push_back({scatterBase, scatterElemType});
  }

  // Reactions and actions have no main input: what comes before them in the
  // stream is the trigger that decides whether they run (below)
  if (callType == CallableType::Module || callType == CallableType::Loop) {

    int outArgCount = CallArgs.size();
    processArgGroup(state, InArgs, CalleeF, CallArgs, false, nullptr,
                    &InArgsDataType);

    if (protoIt != state.FunctionProtos.end()) {
      const auto &proto = *protoIt->second;
      for (size_t k = 0; k < proto.getOutArgs().size() &&
                         k < static_cast<size_t>(outArgCount);
           ++k) {
        checkArgumentType(Callee, proto.getOutArgs()[k], CallArgs[k].second);
      }
      // Inputs grouped into one array below are not checked here.
      if (CallArgs.size() <= static_cast<size_t>(outArgCount) + 1) {
        for (size_t k = 0; k < proto.getInArgs().size() &&
                           outArgCount + k < CallArgs.size();
             ++k) {
          checkArgumentType(Callee, proto.getInArgs()[k],
                            CallArgs[outArgCount + k].second);
        }
      }
    }

    // Group main inputs into array if not external.
    // Modules and Loops take a single entity, so
    // multiple inputs must be grouped into an array

    if (CallArgs.size() > outArgCount + 1) {
      size_t arraySize = CallArgs.size() - outArgCount;
      llvm::Type *elemType =
          (!InArgsDataType.empty() && InArgsDataType[0] &&
           !InArgsDataType[0]->isVoidTy())
              ? InArgsDataType[0]
              : ((outArgCount < CallArgs.size() &&
                  CallArgs[outArgCount].second.has_value() &&
                  CallArgs[outArgCount].second.value() &&
                  !CallArgs[outArgCount].second.value()->isVoidTy())
                     ? CallArgs[outArgCount].second.value()
                     : llvm::Type::getInt32Ty(*state.TheContext));

      llvm::Function *TheFunction =
          state.Builder->GetInsertBlock()->getParent();
      size_t allocCount = (arraySize > 0) ? arraySize : 1;
      llvm::ArrayType *arrayTy = llvm::ArrayType::get(elemType, allocCount);
      llvm::AllocaInst *arrayAlloc = state.CreateEntryBlockAlloca(
          TheFunction, "array_intermediate", arrayTy);
      llvm::Value *zero = state.Builder->getInt32(0);
      llvm::Value *firstElemPtr = state.Builder->CreateInBoundsGEP(
          arrayTy, arrayAlloc, {zero, zero}, "array_base");

      for (size_t i = 0; i < arraySize; ++i) {
        llvm::Value *index = llvm::ConstantInt::get(
            llvm::Type::getInt32Ty(*state.TheContext), i);

        llvm::Value *gepPtr = state.Builder->CreateInBoundsGEP(
            elemType, firstElemPtr, index, "array_element_ptr");

        llvm::Value *val = CallArgs[outArgCount + i].first;
        if (val->getType()->isPointerTy()) {
          llvm::Type *loadType = CallArgs[outArgCount + i].second.has_value()
                                     ? CallArgs[outArgCount + i].second.value()
                                     : elemType;
          val = state.Builder->CreateLoad(loadType, val, "array_elem");
        } else if (val->getType() != elemType) {
          if (val->getType()->isIntegerTy() && elemType->isFloatingPointTy()) {
            val = state.Builder->CreateSIToFP(val, elemType, "array_cast");
          } else if (val->getType()->isFloatingPointTy() &&
                     elemType->isIntegerTy()) {
            val = state.Builder->CreateFPToSI(val, elemType, "array_cast");
          }
        }
        state.Builder->CreateStore(val, gepPtr);
      }
      CallArgs.resize(outArgCount);
      CallArgs.push_back({firstElemPtr, elemType});
      if (Logger::isDebugEnabled()) {
        std::string s;
        llvm::raw_string_ostream rso(s);
        rso << "Grouped inputs into array: ";
        arrayAlloc->print(rso);
        LOG_DEBUG() << rso.str() << "\n";
      }
    }
  } else if (callType == CallableType::External) {
    if (CalleeF->hasFnAttribute("stride.constrained_list")) {
      size_t prefixCount = 0;
      if (CalleeF->hasFnAttribute("stride.variadic_prefix")) {
        auto attr = CalleeF->getFnAttribute("stride.variadic_prefix");
        prefixCount = std::stoull(attr.getValueAsString().str());
      }
      if (prefixCount > 0 && prefixCount <= InArgs.size()) {
        std::vector<std::unique_ptr<ExprAST>> prefixArgs;
        prefixArgs.reserve(prefixCount);
        for (size_t i = 0; i < prefixCount; ++i) {
          prefixArgs.push_back(std::move(InArgs[i]));
        }
        processArgGroup(state, prefixArgs, CalleeF, CallArgs);
        for (size_t i = 0; i < prefixCount; ++i) {
          InArgs[i] = std::move(prefixArgs[i]);
        }
      }

      size_t numVarArgs =
          (InArgs.size() >= prefixCount) ? (InArgs.size() - prefixCount) : 0;
      llvm::Type *i32Ty = llvm::Type::getInt32Ty(*state.TheContext);

      if (CalleeF->hasFnAttribute("stride.variadic_heterogeneous")) {
        llvm::Type *doubleTy = state.realType();
        llvm::Type *strTy = state.typesMap[DataTypes::String];
        llvm::StructType *fmtArgTy = llvm::StructType::get(
            *state.TheContext, {i32Ty, i32Ty, doubleTy, strTy});

        llvm::Function *TheFunction =
            state.Builder->GetInsertBlock()->getParent();
        size_t allocCount = (numVarArgs > 0) ? numVarArgs : 1;
        llvm::ArrayType *arrayTy = llvm::ArrayType::get(fmtArgTy, allocCount);
        llvm::AllocaInst *arrayAlloc =
            state.CreateEntryBlockAlloca(TheFunction, "varg_fmt_array", arrayTy);
        llvm::Value *zero = state.Builder->getInt32(0);
        llvm::Value *firstElemPtr = state.Builder->CreateInBoundsGEP(
            arrayTy, arrayAlloc, {zero, zero}, "varg_fmt_base");

        for (size_t k = 0; k < numVarArgs; ++k) {
          size_t argIdx = prefixCount + k;
          auto [argVal, argType] = InArgs[argIdx]->codegen(state);
          if (!argVal) {
            ++state.compileErrors; // the call can't be built
            return {nullptr, std::nullopt};
          }
          llvm::Type *valType =
              (argType.has_value() && argType.value() &&
               !argType.value()->isVoidTy())
                  ? argType.value()
                  : ((argIdx < InArgsDataType.size() &&
                      InArgsDataType[argIdx] &&
                      !InArgsDataType[argIdx]->isVoidTy())
                         ? InArgsDataType[argIdx]
                         : argVal->getType());
          if (argVal->getType()->isPointerTy()) {
            if (auto *varExpr =
                    dynamic_cast<VariableExprAST *>(InArgs[argIdx].get())) {
              auto indeces = varExpr->getIndices();
              if (!indeces.empty()) {
                llvm::Type *gepElemType =
                    valType->isArrayTy()
                        ? static_cast<llvm::ArrayType *>(valType)
                              ->getElementType()
                        : valType;
                argVal = state.createCheckedArrayLoad(
                    valType, argVal, indeces, varExpr->getName(),
                    varExpr->getIndexDataType());
                valType = gepElemType;
              } else {
                argVal = state.Builder->CreateLoad(valType, argVal, "varg_val");
              }
            } else {
              argVal = state.Builder->CreateLoad(valType, argVal, "varg_val");
            }
          }

          llvm::Value *elemPtr = state.Builder->CreateInBoundsGEP(
              fmtArgTy, firstElemPtr, state.Builder->getInt32(k),
              "varg_elem_ptr");
          llvm::Value *tagPtr = state.Builder->CreateStructGEP(
              fmtArgTy, elemPtr, 0, "varg_tag_ptr");

          if (valType == strTy || argVal->getType() == strTy) {
            state.Builder->CreateStore(state.Builder->getInt32(3), tagPtr);
            llvm::Value *strFieldPtr = state.Builder->CreateStructGEP(
                fmtArgTy, elemPtr, 3, "varg_str_ptr");
            state.Builder->CreateStore(argVal, strFieldPtr);
          } else if (valType->isFloatingPointTy() ||
                     argVal->getType()->isFloatingPointTy()) {
            state.Builder->CreateStore(state.Builder->getInt32(1), tagPtr);
            llvm::Value *realFieldPtr = state.Builder->CreateStructGEP(
                fmtArgTy, elemPtr, 2, "varg_real_ptr");
            if (argVal->getType() != doubleTy) {
              argVal = state.Builder->CreateFPCast(argVal, doubleTy,
                                                   "varg_fpcast");
            }
            state.Builder->CreateStore(argVal, realFieldPtr);
          } else if (valType->isIntegerTy(1) ||
                     argVal->getType()->isIntegerTy(1)) {
            state.Builder->CreateStore(state.Builder->getInt32(2), tagPtr);
            llvm::Value *intFieldPtr = state.Builder->CreateStructGEP(
                fmtArgTy, elemPtr, 1, "varg_bool_ptr");
            llvm::Value *extVal =
                state.Builder->CreateZExt(argVal, i32Ty, "varg_zext");
            state.Builder->CreateStore(extVal, intFieldPtr);
          } else {
            state.Builder->CreateStore(state.Builder->getInt32(0), tagPtr);
            llvm::Value *intFieldPtr = state.Builder->CreateStructGEP(
                fmtArgTy, elemPtr, 1, "varg_int_ptr");
            if (argVal->getType() != i32Ty &&
                argVal->getType()->isIntegerTy()) {
              argVal = state.Builder->CreateIntCast(argVal, i32Ty, true,
                                                    "varg_intcast");
            }
            state.Builder->CreateStore(argVal, intFieldPtr);
          }
        }
        CallArgs.push_back({firstElemPtr, fmtArgTy});
        CallArgs.push_back({state.Builder->getInt32(numVarArgs), i32Ty});
      } else {
        llvm::Type *elemType =
            (prefixCount < InArgsDataType.size() &&
             InArgsDataType[prefixCount] &&
             !InArgsDataType[prefixCount]->isVoidTy())
                ? InArgsDataType[prefixCount]
                : state.typesMap[DataTypes::String];

        llvm::Function *TheFunction =
            state.Builder->GetInsertBlock()->getParent();
        size_t allocCount = (numVarArgs > 0) ? numVarArgs : 1;
        llvm::ArrayType *arrayTy = llvm::ArrayType::get(elemType, allocCount);
        llvm::AllocaInst *arrayAlloc =
            state.CreateEntryBlockAlloca(TheFunction, "clist_array", arrayTy);
        llvm::Value *zero = state.Builder->getInt32(0);
        llvm::Value *firstElemPtr = state.Builder->CreateInBoundsGEP(
            arrayTy, arrayAlloc, {zero, zero}, "clist_base");

        for (size_t k = 0; k < numVarArgs; ++k) {
          size_t argIdx = prefixCount + k;
          auto [argVal, argType] = InArgs[argIdx]->codegen(state);
          if (!argVal) {
            ++state.compileErrors; // the call can't be built
            return {nullptr, std::nullopt};
          }
          llvm::Type *valType =
              (argType.has_value() && argType.value() &&
               !argType.value()->isVoidTy())
                  ? argType.value()
                  : elemType;
          if (argVal->getType()->isPointerTy()) {
            argVal = state.Builder->CreateLoad(valType, argVal, "elem_val");
          }
          llvm::Value *index = llvm::ConstantInt::get(i32Ty, k);
          llvm::Value *gepPtr = state.Builder->CreateInBoundsGEP(
              elemType, firstElemPtr, index, "elem_ptr");
          state.Builder->CreateStore(argVal, gepPtr);
        }
        CallArgs.push_back({firstElemPtr, elemType});
        CallArgs.push_back({state.Builder->getInt32(numVarArgs), i32Ty});
      }
    } else {
      processArgGroup(state, InArgs, CalleeF, CallArgs, false, nullptr,
                      &InArgsDataType);
    }
    // processArgGroup(state, InternalArgs, CalleeF, CallArgs)
    if (CalleeF->hasFnAttribute("stride.status") &&
        CalleeF->getFnAttribute("stride.status").getValueAsString() ==
            "pointer") {
      // The status comes back through a trailing pointer
      llvm::Function *TheFunction = state.Builder->GetInsertBlock()->getParent();
      statusSlot = state.CreateEntryBlockAlloca(
          TheFunction, "call_status", llvm::Type::getInt8Ty(*state.TheContext));
      state.Builder->CreateStore(state.Builder->getInt8(0), statusSlot);
      CallArgs.push_back(
          {statusSlot, llvm::PointerType::get(*state.TheContext, 0)});
    }
    if (CalleeF->hasFnAttribute("stride.struct_out") && !OutArgs.empty()) {
      // Struct results are written through a trailing out pointer
      auto [outPtr, outTy] = OutArgs[0]->codegen(state);
      std::string outVarName;
      if (auto *varExpr = dynamic_cast<VariableExprAST *>(OutArgs[0].get())) {
        outVarName = varExpr->getName();
        auto indeces = varExpr->getIndices();
        if (!indeces.empty() && outPtr && outPtr->getType()->isPointerTy()) {
          llvm::Type *gepElemType = nullptr;
          outPtr = state.createCheckedElementPtr(
              outTy.value_or(state.typesMap[DataTypes::String]), outPtr,
              indeces, varExpr->getIndexDataType(), gepElemType,
              /*isWrite=*/true, outVarName);
          outTy = gepElemType;
        }
      }
      if (outPtr && outPtr->getType()->isPointerTy()) {
        if (CalleeF->hasFnAttribute("stride.result_size")) {
          // Scratch for the result's characters, then its size
          std::string kind =
              CalleeF->getFnAttribute("stride.result_size")
                  .getValueAsString()
                  .str();
          StringResultBound result = stringResultBound(
              state, kind, InArgs, PropertyArgs, OutArgs);
          reportStringResultBound(
              state, result, Callee,
              outVarName.empty() ? std::string("the destination") : outVarName,
              m_relativeFilename, m_line, m_column);
          // A result that always fits needs no status recorded
          provenSafe = result.cannotTruncate();
          uint64_t bytes = result.bytes;
          llvm::Type *ptrTy = llvm::PointerType::get(*state.TheContext, 0);
          CallArgs.push_back({state.takeScratch(bytes), ptrTy});
          CallArgs.push_back(
              {state.Builder->getInt32(static_cast<uint32_t>(bytes)),
               llvm::Type::getInt32Ty(*state.TheContext)});
        }
        CallArgs.push_back({outPtr, outTy});
      } else {
        LOG_ERROR() << "No destination storage for struct result of " << Callee
                    << std::endl;
      }
    }
  }
  std::vector<llvm::Type *> calleePropTypes;
  if (protoIt != state.FunctionProtos.end()) {
    for (const auto &arg : protoIt->second->getPropertyArgs()) {
      calleePropTypes.push_back(arg.llvmType);
    }
  }
  processArgGroup(state, PropertyArgs, CalleeF, CallArgs, false, nullptr,
                  calleePropTypes.empty() ? &PropertyArgsDataType : &calleePropTypes);

  if (calleeNeedsState) {
    llvm::Value *statePtrVal = nullptr;
    llvm::Type *ptrTy = llvm::PointerType::get(*state.TheContext, 0);

    if (funcInstance) {
      auto sharedIt = state.sharedModuleStateGlobals.find(funcInstance);
      if (sharedIt != state.sharedModuleStateGlobals.end() &&
          sharedIt->second) {
        statePtrVal = sharedIt->second;
      }
    }

    if (!statePtrVal && state.currentFunctionStatePtr &&
        state.currentFunctionStateInfo) {
      auto childIt =
          state.currentFunctionStateInfo->childIndices.find(funcInstance);
      if (childIt == state.currentFunctionStateInfo->childIndices.end()) {
        std::string childName =
            funcInstance ? ASTQuery::getNodeName(funcInstance) : Callee;
        for (const auto &pair : state.currentFunctionStateInfo->childIndices) {
          if (pair.first && ASTQuery::getNodeName(pair.first) == childName) {
            childIt =
                state.currentFunctionStateInfo->childIndices.find(pair.first);
            break;
          }
        }
      }
      if (childIt != state.currentFunctionStateInfo->childIndices.end()) {
        statePtrVal = state.Builder->CreateStructGEP(
            state.currentFunctionStateInfo->structType,
            state.currentFunctionStatePtr, childIt->second,
            Callee + "_child_state");
      }
    }

    if (!statePtrVal) {
      const auto *calleeInfo = state.getStateStructInfo(funcInstance);
      if (!calleeInfo && state.m_tree) {
        calleeInfo = state.getStateStructInfo(
            ASTQuery::findDeclarationByName(Callee, {}, state.m_tree));
      }
      if (calleeInfo && calleeInfo->structType) {
        llvm::Function *currFunc = state.Builder->GetInsertBlock()->getParent();
        statePtrVal = state.CreateEntryBlockAlloca(currFunc, Callee + "_state",
                                                   calleeInfo->structType);
        llvm::Constant *initConst =
            calleeInfo->defaultConstant
                ? calleeInfo->defaultConstant
                : llvm::Constant::getNullValue(calleeInfo->structType);
        state.Builder->CreateStore(initConst, statePtrVal);
      }
    }

    if (statePtrVal) {
      CallArgs.push_back({statePtrVal, ptrTy});
    }
  }

  if (callType == CallableType::Reaction || !ExternalArgs.empty()) {
    processArgGroup(state, ExternalArgs, CalleeF, CallArgs, false, &tempOuts);
  }

  llvm::FunctionType *calleeFnTy = CalleeF->getFunctionType();
  for (unsigned i = 0, e = PortPropArgs.size(); i != e; ++i) {
    auto [value, type] = PortPropArgs[i]->codegen(state);
    if (value && value->getType()->isPointerTy()) {
      llvm::Type *elemTy = type.has_value()
                               ? type.value()
                               : llvm::Type::getInt32Ty(*state.TheContext);
      value = state.Builder->CreateLoad(elemTy, value, "port_prop_val");
    }
    if (value && CallArgs.size() < calleeFnTy->getNumParams()) {
      llvm::Type *expectedTy = calleeFnTy->getParamType(CallArgs.size());
      if (value->getType() != expectedTy) {
        value = state.convertValue(value, expectedTy, true, true);
        type = expectedTy;
      }
    }
    CallArgs.push_back({std::move(value), type});
  }

  if (Logger::isDebugEnabled()) {
    std::string s;
    llvm::raw_string_ostream rso(s);
    rso << "Callee:\n";
    CalleeF->print(rso);
    rso << "\nCall Arguments: ";
    for (const auto &arg : CallArgs) {
      arg.first->print(rso);
      rso << "|, ";
    }
    LOG_DEBUG() << rso.str() << "\n";
  }
  llvm::CallInst *call;

  if (callType == CallableType::Reaction && !InArgs.empty()) {
    llvm::Value *CondV = loadConditionValue(*InArgs[0], state);
    if (!CondV) {
      return {nullptr, std::nullopt};
    }
    if (Logger::isDebugEnabled()) {
      std::string s;
      llvm::raw_string_ostream rso(s);
      CondV->print(rso);
      LOG_DEBUG() << "CondV: " << rso.str() << "\n";
    }
    // A reaction runs when its trigger is on: the trigger is a switch.
    if (!CondV->getType()->isIntegerTy(1)) {
      LOG_ERROR() << getRelativeFilename() << ":" << getLine()
                  << ": the trigger of reaction " << Callee
                  << " must be a switch" << std::endl;
      ++state.compileErrors;
      return {nullptr, std::nullopt};
    }
    llvm::Function *TheFunction = state.Builder->GetInsertBlock()->getParent();
    llvm::BasicBlock *ThenBB =
        llvm::BasicBlock::Create(*state.TheContext, "then", TheFunction);
    llvm::BasicBlock *MergeBB =
        llvm::BasicBlock::Create(*state.TheContext, "ifcont", TheFunction);

    state.Builder->CreateCondBr(CondV, ThenBB, MergeBB);

    state.Builder->SetInsertPoint(ThenBB);

    std::vector<llvm::Value *> CallArgsValues;
    for (const auto &p : CallArgs) {
      CallArgsValues.push_back(p.first);
    }
    call =
        state.Builder->CreateCall(CalleeF, CallArgsValues, CalleeF->getReturnType()->isVoidTy() ? "" : CalleeF->getName());
    // A callable returns the status it gathered (see FunctionAST::codegen)
    if (callType != CallableType::External &&
        call->getType()->isIntegerTy(32)) {
      state.recordStatus(call);
    }

    state.Builder->CreateBr(MergeBB);
    // ThenBB = state.Builder->GetInsertBlock();
    state.Builder->SetInsertPoint(MergeBB);
  } else {
    std::vector<llvm::Value *> CallArgsValues;
    for (const auto &p : CallArgs) {
      CallArgsValues.push_back(p.first);
    }
    if (callType == CallableType::External) {
      // A polymorphic module variant may only find a platform overload for
      // another numeric type (e.g. fabs for an i32 Abs). Convert to it.
      auto *FT = CalleeF->getFunctionType();
      for (size_t i = 0; i < CallArgsValues.size() && i < FT->getNumParams();
           ++i) {
        CallArgsValues[i] =
            convertScalar(state, CallArgsValues[i], FT->getParamType(i));
      }
    }
    if (CallArgsValues.size() != CalleeF->getFunctionType()->getNumParams() &&
        !CalleeF->getFunctionType()->isVarArg()) {
      LOG_ERROR() << "CallExprAST signature mismatch for " << Callee
                  << ": expected " << CalleeF->getFunctionType()->getNumParams()
                  << " params, got " << CallArgsValues.size() << " args!"
                  << std::endl;
      std::string funcStr;
      llvm::raw_string_ostream rso(funcStr);
      CalleeF->print(rso);
      LOG_ERROR() << "CalleeF:\n" << rso.str() << std::endl;
      for (size_t i = 0; i < CallArgsValues.size(); ++i) {
        std::string argStr;
        llvm::raw_string_ostream argRso(argStr);
        if (CallArgsValues[i]) {
          CallArgsValues[i]->print(argRso);
        } else {
          argRso << "null";
        }
        LOG_ERROR() << "  arg[" << i << "]: " << argRso.str() << std::endl;
      }
    }
    call =
        state.Builder->CreateCall(CalleeF, CallArgsValues, CalleeF->getReturnType()->isVoidTy() ? "" : CalleeF->getName());
    // A callable returns the status it gathered (see FunctionAST::codegen)
    if ((callType == CallableType::Module || callType == CallableType::Loop ||
         callType == CallableType::Reaction) &&
        call->getType()->isIntegerTy(32)) {
      state.recordStatus(call);
    }
  }

  for (size_t i = 0; i < scatterOuts.size(); ++i) {
    llvm::Value *elementPtr = state.Builder->CreateInBoundsGEP(
        scatterElemType, scatterBase, state.Builder->getInt32(i),
        "output_element_ptr");
    llvm::Value *element = state.Builder->CreateLoad(
        scatterElemType, elementPtr, "output_element");
    if (scatterOuts[i].first->getType()->isPointerTy()) {
      state.Builder->CreateStore(
          convertScalar(state, element, scatterOuts[i].second),
          scatterOuts[i].first);
    }
  }

  // The status (stride_status.h) goes into the domain's word and, for a
  // String result, onto the variable; Stride code never sees it
  bool statusReturned =
      CalleeF->hasFnAttribute("stride.status") &&
      CalleeF->getFnAttribute("stride.status").getValueAsString() == "return";
  if ((statusReturned || statusSlot) && !provenSafe) {
    llvm::Value *status =
        statusReturned
            ? static_cast<llvm::Value *>(call)
            : state.Builder->CreateLoad(llvm::Type::getInt8Ty(*state.TheContext),
                                        statusSlot, "call_status");
    auto *outVar = OutArgs.empty()
                       ? nullptr
                       : dynamic_cast<VariableExprAST *>(OutArgs[0].get());
    if (outVar && statusReturned) {
      state.recordStatus(status, outVar->getName(),
                         /* accumulate */ !outVar->getIndices().empty());
    } else {
      state.recordStatus(status);
    }
  }

  // Write to output
  if (callType == CallableType::External) {
    if (!call->getType()->isVoidTy() && !statusReturned && OutArgs.size() > 0) {
      auto [outVal, outType] = OutArgs[0]->codegen(state);
      if (!outVal) {
        ++state.compileErrors; // the result has nowhere to go
        return {nullptr, std::nullopt};
      }
      llvm::Value *result = call;
      auto *outVar = dynamic_cast<VariableExprAST *>(OutArgs[0].get());
      if (outType.has_value() && outType.value()) {
        llvm::Type *targetTy = outType.value();
        if (outVar && !outVar->getIndices().empty() && targetTy->isArrayTy()) {
          targetTy = targetTy->getArrayElementType();
        }
        result = convertScalar(state, result, targetTy);
      }
      if (outVal->getType()->isPointerTy()) {
        if (outVar && !outVar->getIndices().empty()) {
          state.createCheckedArrayStore(outType.value_or(result->getType()),
                                        outVal, outVar->getIndices(), result,
                                        outVar->getName(),
                                        outVar->getIndexDataType());
        } else {
          state.Builder->CreateStore(result, outVal);
        }
      } else if (outVar) {
        // Loop PHI variables are scalar values in NamedValues, not allocas.
        state.NamedValues[outVar->getName()] = {result, result->getType()};
      }
    }
  } else {
    for (const auto &[varName, allocaInst, elemTy] : tempOuts) {
      llvm::Value *loadedVal =
          state.Builder->CreateLoad(elemTy, allocaInst, varName);
      state.NamedValues[varName] = {loadedVal, elemTy};
    }
  }

  // Strings written by the call keep their characters in their own buffer.
  // The call's status is already the variable's; the store adds its own.
  for (const auto &outArg : OutArgs) {
    if (auto *varExpr = dynamic_cast<VariableExprAST *>(outArg.get())) {
      state.commitStringWrite(varExpr->getName(), varExpr->getIndices(),
                              /* freshWrite */ !statusReturned,
                              /* reportStatus */ !provenSafe,
                              varExpr->getIndexDataType());
    }
  }

  return {call, std::nullopt};
}

std::string
LLVMCommandAST::substituteTokens(const std::string &processingTemplate,
                                 const std::vector<std::string> &inTokens,
                                 const std::vector<std::string> &outTokens,
                                 const std::string &arrayIndexStr) {
  std::string result = processingTemplate;

  auto replaceAll = [](std::string &str, const std::string &from,
                       const std::string &to) {
    if (from.empty())
      return;
    size_t startPos = 0;
    while ((startPos = str.find(from, startPos)) != std::string::npos) {
      str.replace(startPos, from.length(), to);
      startPos += to.length();
    }
  };

  replaceAll(result, "%%array_index%%", arrayIndexStr);
  replaceAll(result, "%array_index%", arrayIndexStr);
  replaceAll(result, "array_index", arrayIndexStr);
  replaceAll(result, "%%bundle_index%%", arrayIndexStr);
  replaceAll(result, "%bundle_index%", arrayIndexStr);
  replaceAll(result, "bundle_index", arrayIndexStr);

  for (size_t i = 0; i < outTokens.size(); ++i) {
    replaceAll(result, "%%outtokens:" + std::to_string(i) + "%%", outTokens[i]);
    replaceAll(result, "%outtokens:" + std::to_string(i) + "%", outTokens[i]);
    replaceAll(result, "outtokens:" + std::to_string(i), outTokens[i]);
  }
  if (!outTokens.empty()) {
    replaceAll(result, "%%outtokens%%", outTokens[0]);
    replaceAll(result, "%outtokens%", outTokens[0]);
    replaceAll(result, "outtokens", outTokens[0]);
  }

  for (size_t i = 0; i < inTokens.size(); ++i) {
    replaceAll(result, "%%intokens:" + std::to_string(i) + "%%", inTokens[i]);
    replaceAll(result, "%intokens:" + std::to_string(i) + "%", inTokens[i]);
    replaceAll(result, "intokens:" + std::to_string(i), inTokens[i]);
  }

  return result;
}

std::pair<llvm::Value *, std::optional<llvm::Type *>>
LLVMCommandAST::codegen(StrideCompiler &state) {
  createIntermediate(state, OutArgs, OutArgsDataType);
  std::vector<std::pair<llvm::Value *, std::optional<llvm::Type *>>> CallArgs;

  auto processArg = [&](ExprAST *expr, llvm::Value *val,
                        std::optional<llvm::Type *> elemType)
      -> std::pair<llvm::Value *, std::optional<llvm::Type *>> {
    if (!val) {
      return {nullptr, std::nullopt};
    }
    if (auto *varExpr = dynamic_cast<VariableExprAST *>(expr)) {
      auto indeces = varExpr->getIndices();
      if (!indeces.empty() && val->getType()->isPointerTy()) {
        llvm::Type *rawTy = elemType.value_or(state.realType());
        llvm::Type *gepElemType =
            rawTy->isArrayTy()
                ? static_cast<llvm::ArrayType *>(rawTy)->getElementType()
                : rawTy;
        val = state.createCheckedArrayLoad(rawTy, val, indeces,
                                           varExpr->getName(),
                                           varExpr->getIndexDataType());
        elemType = gepElemType;
      }
    }
    if (val->getType()->isPointerTy()) {
      llvm::Type *loadTy = (elemType.has_value() && elemType.value() &&
                            !elemType.value()->isVoidTy())
                               ? elemType.value()
                               : state.realType();
      val = state.Builder->CreateLoad(loadTy, val, "");
    }
    return {val, elemType};
  };

  std::vector<std::string> inArgSourceTypes;
  for (unsigned i = 0, e = InArgs.size(); i != e; ++i) {
    auto [value, type] = InArgs[i]->codegen(state);
    if (!value) {
      return {nullptr, std::nullopt};
    }
    if (value->getType()->isTokenTy()) {
      auto *list = dynamic_cast<ListExprAST *>(InArgs[i].get());
      assert(list);
      for (const auto &expr : list->elements()) {
        auto [exprValue, exprType] = expr->codegen(state);
        auto processed = processArg(expr.get(), exprValue, exprType);
        if (!processed.first) {
          return {nullptr, std::nullopt};
        }
        CallArgs.push_back(processed);
        inArgSourceTypes.push_back(expr->dataType);
      }
    } else {
      auto processed = processArg(InArgs[i].get(), value, type);
      if (!processed.first) {
        return {nullptr, std::nullopt};
      }
      CallArgs.push_back(processed);
      inArgSourceTypes.push_back(InArgs[i]->dataType);
    }
  }

  size_t inArgCount = CallArgs.size();
  // e.g. a UInt8 into an Int input is zero extended
  for (size_t i = 0; i < inArgCount && i < InArgDataTypes.size(); ++i) {
    auto *converted = state.convertToDataType(
        CallArgs[i].first, inArgSourceTypes[i], InArgDataTypes[i]);
    if (converted != CallArgs[i].first) {
      CallArgs[i] = {converted, converted->getType()};
    }
  }

  for (unsigned i = 0, e = OutArgs.size(); i != e; ++i) {
    auto [value, type] = OutArgs[i]->codegen(state);
    if (!value) {
      return {nullptr, std::nullopt};
    }
    if (value->getType()->isTokenTy()) {
      auto *list = dynamic_cast<ListExprAST *>(OutArgs[i].get());
      assert(list);
      for (const auto &expr : list->elements()) {
        auto [exprValue, exprType] = expr->codegen(state);
        auto processed = processArg(expr.get(), exprValue, exprType);
        if (!processed.first) {
          return {nullptr, std::nullopt};
        }
        CallArgs.push_back(processed);
      }
    } else {
      auto processed = processArg(OutArgs[i].get(), value, type);
      if (!processed.first) {
        return {nullptr, std::nullopt};
      }
      CallArgs.push_back(processed);
    }
  }

  size_t outArgStart = inArgCount;
  size_t outArgCount = CallArgs.size() - inArgCount;

  for (unsigned i = 0, e = ExternalArgs.size(); i != e; ++i) {
    auto [value, type] = ExternalArgs[i]->codegen(state);
    if (!value) {
      return {nullptr, std::nullopt};
    }
    if (value->getType()->isTokenTy()) {
      auto *list = dynamic_cast<ListExprAST *>(ExternalArgs[i].get());
      if (list) {
        for (const auto &expr : list->elements()) {
          auto [exprValue, exprType] = expr->codegen(state);
          auto processed = processArg(expr.get(), exprValue, exprType);
          if (!processed.first) {
            return {nullptr, std::nullopt};
          }
          CallArgs.push_back(processed);
        }
      }
    } else {
      auto processed = processArg(ExternalArgs[i].get(), value, type);
      if (!processed.first) {
        return {nullptr, std::nullopt};
      }
      CallArgs.push_back(processed);
    }
  }

  for (unsigned i = 0, e = PortPropArgs.size(); i != e; ++i) {
    auto [value, type] = PortPropArgs[i]->codegen(state);
    CallArgs.push_back({value, type});
  }

  llvm::Value *outval{nullptr};
  std::optional<llvm::Type *> outtype;

  std::vector<std::string> inTokens;
  std::vector<std::string> outTokens;

  for (size_t i = 0; i < inArgCount; ++i) {
    llvm::Value *val = CallArgs[i].first;
    if (val->hasName() && !val->getName().empty()) {
      inTokens.push_back("%" + val->getName().str());
    } else if (auto *ci = llvm::dyn_cast<llvm::ConstantInt>(val)) {
      inTokens.push_back(std::to_string(ci->getSExtValue()));
    } else if (auto *fp = llvm::dyn_cast<llvm::ConstantFP>(val)) {
      inTokens.push_back(std::to_string(fp->getValueAPF().convertToDouble()));
    } else {
      std::string varName = "in_arg_" + std::to_string(i);
      val->setName(varName);
      inTokens.push_back("%" + varName);
    }
  }

  for (size_t i = 0; i < outArgCount; ++i) {
    outTokens.push_back("%out_" + std::to_string(i));
  }
  if (outTokens.empty()) {
    outTokens.push_back("%res");
  }

  std::string arrayIndexStr = "0";
  std::string substituted =
      substituteTokens(command, inTokens, outTokens, arrayIndexStr);
  LOG_DEBUG() << "LLVM command '" << command << "' at " << locationText()
              << " expands to: " << substituted << std::endl;

  // Dispatch: llvm:: prefix means a native LLVM IR instruction.
  // Format: "llvm::<mnemonic> [operands...]"
  if (substituted == " = ") {
    outval = CallArgs.size() > 0 ? CallArgs[0].first : nullptr;
    outtype = CallArgs.size() > 0 ? CallArgs[0].second : std::nullopt;
  } else if (substituted.find("llvm::") != std::string::npos) {
    size_t llvmPos = substituted.find("llvm::");
    std::string instr =
        substituted.substr(llvmPos + 6); // strip up to and including "llvm::"
    llvm::Value *lhs = nullptr;
    llvm::Value *rhs = nullptr;

    auto resolveOperand = [&](const std::string &opStr) -> llvm::Value * {
      for (size_t i = 0; i < inTokens.size(); ++i) {
        if (opStr == inTokens[i]) {
          return CallArgs[i].first;
        }
      }
      for (size_t i = 0; i < outTokens.size(); ++i) {
        if (opStr == outTokens[i]) {
          if (outArgStart + i < CallArgs.size()) {
            return CallArgs[outArgStart + i].first;
          }
        }
      }
      return nullptr;
    };

    auto parseLiteral = [&](const std::string &str,
                            llvm::Type *type) -> llvm::Value * {
      try {
        if (type->isDoubleTy()) {
          return llvm::ConstantFP::get(*state.TheContext,
                                       llvm::APFloat(std::stod(str)));
        } else if (type->isFloatTy()) {
          return llvm::ConstantFP::get(*state.TheContext,
                                       llvm::APFloat((float)std::stof(str)));
        } else if (type->isIntegerTy(32)) {
          return llvm::ConstantInt::get(*state.TheContext,
                                        llvm::APInt(32, std::stoi(str)));
        } else if (type->isIntegerTy(64)) {
          return llvm::ConstantInt::get(*state.TheContext,
                                        llvm::APInt(64, std::stoll(str)));
        } else if (type->isIntegerTy(1)) {
          if (str == "true" || str == "1") {
            return llvm::ConstantInt::getTrue(*state.TheContext);
          } else if (str == "false" || str == "0") {
            return llvm::ConstantInt::getFalse(*state.TheContext);
          }
          return llvm::ConstantInt::get(*state.TheContext,
                                        llvm::APInt(1, std::stoi(str)));
        }
      } catch (...) {
      }
      return nullptr;
    };

    if (instr.rfind("select", 0) == 0) {
      size_t firstComma = instr.find(',');
      size_t secondComma =
          (firstComma != std::string::npos) ? instr.find(',', firstComma + 1) : std::string::npos;
      std::string op0Str, op1Str, op2Str;
      if (firstComma != std::string::npos && secondComma != std::string::npos) {
        op0Str = instr.substr(0, firstComma);
        size_t lastSpace = op0Str.find_last_of(" \t");
        if (lastSpace != std::string::npos) {
          op0Str = op0Str.substr(lastSpace + 1);
        }
        op1Str = instr.substr(firstComma + 1, secondComma - firstComma - 1);
        op1Str.erase(0, op1Str.find_first_not_of(" \t"));
        op1Str.erase(op1Str.find_last_not_of(" \t\r\n") + 1);

        op2Str = instr.substr(secondComma + 1);
        op2Str.erase(0, op2Str.find_first_not_of(" \t"));
        op2Str.erase(op2Str.find_last_not_of(" \t\r\n") + 1);
      }

      llvm::Value *cond = resolveOperand(op0Str);
      llvm::Value *trueVal = resolveOperand(op1Str);
      llvm::Value *falseVal = resolveOperand(op2Str);

      if (!cond && CallArgs.size() > 0)
        cond = CallArgs[0].first;
      if (!trueVal && CallArgs.size() > 1)
        trueVal = CallArgs[1].first;
      if (!falseVal && CallArgs.size() > 2)
        falseVal = CallArgs[2].first;

      if (!trueVal && falseVal)
        trueVal = parseLiteral(op1Str, falseVal->getType());
      if (!falseVal && trueVal)
        falseVal = parseLiteral(op2Str, trueVal->getType());

      if (cond && trueVal && falseVal) {
        if (cond->getType()->isIntegerTy() && !cond->getType()->isIntegerTy(1)) {
          cond = state.Builder->CreateICmpNE(
              cond, llvm::ConstantInt::get(cond->getType(), 0), "tobool");
        } else if (cond->getType()->isFloatingPointTy()) {
          cond = state.Builder->CreateFCmpONE(
              cond, llvm::ConstantFP::get(cond->getType(), 0.0), "tobool");
        }

        if (trueVal->getType() != falseVal->getType()) {
          if (trueVal->getType()->isFloatingPointTy() &&
              falseVal->getType()->isIntegerTy()) {
            falseVal = state.Builder->CreateSIToFP(
                falseVal, trueVal->getType(), "sitofp");
          } else if (trueVal->getType()->isIntegerTy() &&
                     falseVal->getType()->isFloatingPointTy()) {
            trueVal = state.Builder->CreateSIToFP(
                trueVal, falseVal->getType(), "sitofp");
          } else if (trueVal->getType()->isIntegerTy() &&
                     falseVal->getType()->isIntegerTy()) {
            unsigned tBits = trueVal->getType()->getIntegerBitWidth();
            unsigned fBits = falseVal->getType()->getIntegerBitWidth();
            if (tBits < fBits) {
              trueVal = state.Builder->CreateIntCast(
                  trueVal, falseVal->getType(), true, "intcast");
            } else if (fBits < tBits) {
              falseVal = state.Builder->CreateIntCast(
                  falseVal, trueVal->getType(), true, "intcast");
            }
          }
        }

        outval = state.Builder->CreateSelect(cond, trueVal, falseVal, "seltmp");
        outtype = trueVal->getType();
      }
    } else if (instr.rfind("gpio ", 0) == 0) {
      // GPIO register access for the DigitalIO modules, at the width iN of
      // the framework's GPIO registers. Addresses are integers.
      //   "llvm::gpio write iN level, set, clear, setMask, clearMask, rmw"
      //     rmw: register = level ? reg | setMask : reg & ~clearMask at set
      //     otherwise: store (level ? setMask : clearMask) at (level ? set : clear)
      //   "<out> = llvm::gpio read iN address, mask"   (register & mask) != 0
      //   "llvm::gpio modify iN address, clearMask, setBits, rmw"
      //     rmw: register = (register & ~clearMask) | setBits; else store setBits
      // With constant operands (a pin known at compile time) the branches fold
      // and a write is one store, or one sbi/cbi on AVR.
      auto trimText = [](std::string s) {
        s.erase(0, s.find_first_not_of(" \t"));
        size_t last = s.find_last_not_of(" \t\r\n");
        s.erase(last == std::string::npos ? 0 : last + 1);
        return s;
      };
      std::string rest = trimText(instr.substr(5));
      size_t opEnd = rest.find_first_of(" \t");
      std::string op = rest.substr(0, opEnd);
      rest = opEnd == std::string::npos ? "" : trimText(rest.substr(opEnd));
      size_t typeEnd = rest.find_first_of(" \t,");
      std::string typeStr = rest.substr(0, typeEnd);
      rest = typeEnd == std::string::npos ? "" : trimText(rest.substr(typeEnd));
      unsigned bits = 0;
      if (typeStr.size() > 1 && typeStr[0] == 'i') {
        try {
          bits = static_cast<unsigned>(std::stoul(typeStr.substr(1)));
        } catch (...) {
        }
      }
      if (bits != 8 && bits != 16 && bits != 32 && bits != 64) {
        LOG_ERROR() << "ERROR: llvm::gpio needs a type of i8, i16, i32 or i64: "
                    << instr << std::endl;
        return {nullptr, std::nullopt};
      }
      llvm::Type *regTy = llvm::Type::getIntNTy(*state.TheContext, bits);
      std::vector<llvm::Value *> ops;
      size_t start = 0;
      while (start <= rest.size() && !rest.empty()) {
        size_t comma = rest.find(',', start);
        std::string text = trimText(rest.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start));
        llvm::Value *v = resolveOperand(text);
        if (!v) {
          try {
            size_t used = 0;
            long long literal = std::stoll(text, &used, 0);
            if (used == text.size()) {
              v = llvm::ConstantInt::get(regTy, literal, true);
            }
          } catch (...) {
          }
        }
        if (!v) {
          LOG_ERROR() << "ERROR: llvm::gpio operand '" << text
                      << "' is not an input or integer: " << instr << std::endl;
          return {nullptr, std::nullopt};
        }
        ops.push_back(v);
        if (comma == std::string::npos) {
          break;
        }
        start = comma + 1;
      }
      auto &B = *state.Builder;
      llvm::Type *intPtrTy =
          state.TheModule->getDataLayout().getIntPtrType(*state.TheContext);
      auto asInt = [&](llvm::Value *v, llvm::Type *ty) -> llvm::Value * {
        if (v->getType()->isFloatingPointTy()) {
          return B.CreateFPToUI(v, ty);
        }
        return B.CreateZExtOrTrunc(v, ty);
      };
      auto asBool = [&](llvm::Value *v) -> llvm::Value * {
        if (v->getType()->isIntegerTy(1)) {
          return v;
        }
        if (v->getType()->isFloatingPointTy()) {
          return B.CreateFCmpONE(v, llvm::ConstantFP::get(v->getType(), 0.0));
        }
        return B.CreateICmpNE(v, llvm::ConstantInt::get(v->getType(), 0));
      };
      auto ptrOf = [&](llvm::Value *address) {
        return B.CreateIntToPtr(asInt(address, intPtrTy),
                                llvm::PointerType::get(*state.TheContext, 0),
                                "reg");
      };
      // Emits `then` when cond holds and `otherwise` when not, joined after.
      auto branch = [&](llvm::Value *cond, const std::function<void()> &then,
                        const std::function<void()> &otherwise) {
        if (auto *c = llvm::dyn_cast<llvm::ConstantInt>(cond)) {
          c->isZero() ? otherwise() : then();
          return;
        }
        llvm::Function *fn = B.GetInsertBlock()->getParent();
        auto *thenBB = llvm::BasicBlock::Create(*state.TheContext, "gpio.rmw", fn);
        auto *elseBB = llvm::BasicBlock::Create(*state.TheContext, "gpio.store", fn);
        auto *mergeBB = llvm::BasicBlock::Create(*state.TheContext, "gpio.done", fn);
        B.CreateCondBr(cond, thenBB, elseBB);
        B.SetInsertPoint(thenBB);
        then();
        B.CreateBr(mergeBB);
        B.SetInsertPoint(elseBB);
        otherwise();
        B.CreateBr(mergeBB);
        B.SetInsertPoint(mergeBB);
      };

      if (op == "write" && ops.size() == 6) {
        llvm::Value *level = asBool(ops[0]);
        llvm::Value *setAddr = ops[1];
        llvm::Value *clearAddr = ops[2];
        llvm::Value *setMask = asInt(ops[3], regTy);
        llvm::Value *clearMask = asInt(ops[4], regTy);
        llvm::Value *rmw = asBool(ops[5]);
        auto doRmw = [&] {
          // One branch per level, so each is a read-modify-write with a
          // constant mask: sbi in one and cbi in the other on AVR.
          branch(
              level,
              [&] {
                llvm::Value *ptr = ptrOf(setAddr);
                llvm::Value *old = B.CreateLoad(regTy, ptr, true, "regval");
                outval = B.CreateStore(B.CreateOr(old, setMask), ptr, true);
              },
              [&] {
                llvm::Value *ptr = ptrOf(setAddr);
                llvm::Value *old = B.CreateLoad(regTy, ptr, true, "regval");
                outval = B.CreateStore(
                    B.CreateAnd(old, B.CreateNot(clearMask)), ptr, true);
              });
        };
        branch(
            rmw,
            [&] {
              if (state.isAvrTarget()) {
                // When a WriteReadModify port is shared between an
                // ExecutionInterrupt domain and a cooperative domain,
                // CodeResolver sets clearAddress = 0 (!= setAddress) on the
                // cooperative call so we wrap the RMW in SREG save + cli +
                // SREG restore.
                llvm::Value *needGuard = B.CreateICmpNE(
                    asInt(setAddr, intPtrTy), asInt(clearAddr, intPtrTy));
                branch(
                    needGuard,
                    [&] {
                      llvm::Value *sregPtr =
                          ptrOf(llvm::ConstantInt::get(intPtrTy, 0x5F));
                      llvm::Value *savedSreg =
                          B.CreateLoad(regTy, sregPtr, true, "sreg");
                      auto *voidFnTy = llvm::FunctionType::get(
                          llvm::Type::getVoidTy(*state.TheContext), false);
                      B.CreateCall(llvm::InlineAsm::get(
                          voidFnTy, "cli", "~{memory}", true));
                      doRmw();
                      B.CreateStore(savedSreg, sregPtr, true);
                    },
                    doRmw);
              } else {
                doRmw();
              }
            },
            [&] {
              llvm::Value *addr = B.CreateSelect(level, asInt(setAddr, intPtrTy),
                                                 asInt(clearAddr, intPtrTy));
              llvm::Value *value = B.CreateSelect(level, setMask, clearMask);
              outval = B.CreateStore(value, ptrOf(addr), true);
            });
      } else if (op == "read" && ops.size() == 2) {
        llvm::Value *value = B.CreateLoad(regTy, ptrOf(ops[0]), true, "regval");
        llvm::Value *masked = B.CreateAnd(value, asInt(ops[1], regTy));
        outval = B.CreateICmpNE(masked, llvm::ConstantInt::get(regTy, 0), "pin");
        outtype = llvm::Type::getInt1Ty(*state.TheContext);
      } else if (op == "modify" && ops.size() == 4) {
        llvm::Value *ptr = ptrOf(ops[0]);
        llvm::Value *clearMask = asInt(ops[1], regTy);
        llvm::Value *setBits = asInt(ops[2], regTy);
        branch(
            asBool(ops[3]),
            [&] {
              llvm::Value *old = B.CreateLoad(regTy, ptr, true, "regval");
              llvm::Value *cleared = B.CreateAnd(old, B.CreateNot(clearMask));
              outval = B.CreateStore(B.CreateOr(cleared, setBits), ptr, true);
            },
            [&] { outval = B.CreateStore(setBits, ptr, true); });
      } else {
        LOG_ERROR() << "ERROR: unknown llvm::gpio instruction or operand count: "
                    << instr << std::endl;
        return {nullptr, std::nullopt};
      }
    } else if (instr.rfind("pio ", 0) == 0) {
      // PIO instructions are encoded directly into @__stride_pio_<Domain>_instrs
      // by PioEncoder. On the CPU side, produce a dummy zero value if the
      // platformModule has an output (PioPull, PioShiftIn).
      llvm::Type *i32Ty = llvm::Type::getInt32Ty(*state.TheContext);
      if (!OutArgs.empty()) {
        outval = llvm::ConstantInt::get(i32Ty, 0, false);
        outtype = i32Ty;
      } else {
        outval = llvm::ConstantInt::get(i32Ty, 0, false);
      }
    } else if (instr.rfind("mmio ", 0) == 0) {
      // Pure Stride/LLVM peripheral driver primitives:
      //   "llvm::mmio modify iN <addr>, <clearMask>, <setBits>"
      //   "<out> = llvm::mmio wait iN <addr>, <mask>, <expected>, <errorMask>, <timeoutCycles>"
      //   "llvm::mmio delay <cycles>"
      auto trim = [](std::string s) {
        s.erase(0, s.find_first_not_of(" \t"));
        size_t last = s.find_last_not_of(" \t\r\n");
        s.erase(last == std::string::npos ? 0 : last + 1);
        return s;
      };
      auto splitCommas = [&](const std::string &s) {
        std::vector<std::string> parts;
        size_t pos = 0;
        while (pos <= s.size()) {
          size_t comma = s.find(',', pos);
          parts.push_back(trim(comma == std::string::npos
                                   ? s.substr(pos)
                                   : s.substr(pos, comma - pos)));
          if (comma == std::string::npos) {
            break;
          }
          pos = comma + 1;
        }
        return parts;
      };
      auto toPtr = [&](llvm::Value *addr) -> llvm::Value * {
        if (addr->getType()->isPointerTy()) {
          return addr;
        }
        llvm::Type *intPtrTy =
            state.TheModule->getDataLayout().getIntPtrType(*state.TheContext);
        if (addr->getType()->isFloatingPointTy()) {
          addr = state.Builder->CreateFPToUI(addr, intPtrTy);
        } else {
          addr = state.Builder->CreateZExtOrTrunc(addr, intPtrTy);
        }
        return state.Builder->CreateIntToPtr(
            addr, llvm::PointerType::get(*state.TheContext, 0), "mmio_ptr");
      };
      auto toInt = [&](llvm::Value *v, llvm::Type *ty) -> llvm::Value * {
        if (v->getType()->isFloatingPointTy()) {
          return state.Builder->CreateFPToUI(v, ty);
        }
        return state.Builder->CreateZExtOrTrunc(v, ty);
      };
      auto parseOperand = [&](const std::string &text,
                              llvm::Type *ty) -> llvm::Value * {
        std::string op = trim(text);
        if (auto *v = resolveOperand(op)) {
          return toInt(v, ty);
        }
        try {
          size_t used = 0;
          long long literal = std::stoll(op, &used, 0);
          if (used == op.size()) {
            return llvm::ConstantInt::get(ty, literal, true);
          }
        } catch (...) {
        }
        return nullptr;
      };

      std::string rest = trim(instr.substr(5));
      size_t opEnd = rest.find_first_of(" \t");
      std::string subOp = opEnd == std::string::npos ? rest : rest.substr(0, opEnd);
      std::string argsStr = opEnd == std::string::npos ? "" : trim(rest.substr(opEnd));
      auto &B = *state.Builder;
      auto &Ctx = *state.TheContext;

      if (subOp == "delay") {
        llvm::Type *i32Ty = llvm::Type::getInt32Ty(Ctx);
        llvm::Value *cycles = parseOperand(argsStr, i32Ty);
        if (!cycles) {
          LOG_ERROR() << "ERROR: llvm::mmio delay needs a cycle count: " << instr
                      << std::endl;
          return {nullptr, std::nullopt};
        }
        llvm::Function *fn = B.GetInsertBlock()->getParent();
        llvm::BasicBlock *preBB = B.GetInsertBlock();
        llvm::BasicBlock *loopBB = llvm::BasicBlock::Create(Ctx, "mmio.delay", fn);
        llvm::BasicBlock *doneBB = llvm::BasicBlock::Create(Ctx, "mmio.delay.done", fn);
        llvm::Value *hasAny = B.CreateICmpUGT(cycles, llvm::ConstantInt::get(i32Ty, 0));
        B.CreateCondBr(hasAny, loopBB, doneBB);

        B.SetInsertPoint(loopBB);
        llvm::PHINode *rem = B.CreatePHI(i32Ty, 2, "rem");
        rem->addIncoming(cycles, preBB);
        auto *asmTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), false);
        auto *barrier = llvm::InlineAsm::get(asmTy, "", "~{memory}", true);
        B.CreateCall(asmTy, barrier);
        llvm::Value *next = B.CreateSub(rem, llvm::ConstantInt::get(i32Ty, 1));
        rem->addIncoming(next, loopBB);
        llvm::Value *cont = B.CreateICmpNE(next, llvm::ConstantInt::get(i32Ty, 0));
        B.CreateCondBr(cont, loopBB, doneBB);

        B.SetInsertPoint(doneBB);
        outval = llvm::ConstantInt::get(i32Ty, 0);
      } else if (subOp == "modify" || subOp == "wait") {
        size_t tyEnd = argsStr.find_first_of(" \t");
        std::string tyStr = tyEnd == std::string::npos ? "" : argsStr.substr(0, tyEnd);
        unsigned bits = 0;
        if (tyStr.size() > 1 && tyStr[0] == 'i') {
          try {
            bits = static_cast<unsigned>(std::stoul(tyStr.substr(1)));
          } catch (...) {
            bits = 0;
          }
        }
        if (bits != 8 && bits != 16 && bits != 32 && bits != 64) {
          LOG_ERROR() << "ERROR: llvm::mmio " << subOp
                      << " needs width i8/i16/i32/i64: " << instr << std::endl;
          return {nullptr, std::nullopt};
        }
        llvm::Type *accTy = llvm::Type::getIntNTy(Ctx, bits);
        auto parts = splitCommas(trim(argsStr.substr(tyEnd)));
        if (subOp == "modify") {
          if (parts.size() != 3) {
            LOG_ERROR() << "ERROR: llvm::mmio modify expects 3 operands: " << instr
                        << std::endl;
            return {nullptr, std::nullopt};
          }
          llvm::Value *addr = parseOperand(parts[0], accTy);
          llvm::Value *clearMask = parseOperand(parts[1], accTy);
          llvm::Value *setBits = parseOperand(parts[2], accTy);
          if (!addr || !clearMask || !setBits) {
            LOG_ERROR() << "ERROR: invalid operand in llvm::mmio modify: " << instr
                        << std::endl;
            return {nullptr, std::nullopt};
          }
          llvm::Value *ptr = toPtr(addr);
          llvm::Value *cur = B.CreateLoad(accTy, ptr, true, "mmio_cur");
          llvm::Value *next = B.CreateOr(B.CreateAnd(cur, B.CreateNot(clearMask)), setBits);
          outval = B.CreateStore(next, ptr, true);
        } else {
          if (parts.size() != 5) {
            LOG_ERROR() << "ERROR: llvm::mmio wait expects 5 operands: " << instr
                        << std::endl;
            return {nullptr, std::nullopt};
          }
          llvm::Type *i32Ty = llvm::Type::getInt32Ty(Ctx);
          llvm::Type *i8Ty = llvm::Type::getInt8Ty(Ctx);
          llvm::Value *addr = parseOperand(parts[0], accTy);
          llvm::Value *mask = parseOperand(parts[1], accTy);
          llvm::Value *expected = parseOperand(parts[2], accTy);
          llvm::Value *errMask = parseOperand(parts[3], accTy);
          llvm::Value *timeout = parseOperand(parts[4], i32Ty);
          if (!addr || !mask || !expected || !errMask || !timeout) {
            LOG_ERROR() << "ERROR: invalid operand in llvm::mmio wait: " << instr
                        << std::endl;
            return {nullptr, std::nullopt};
          }
          llvm::Value *ptr = toPtr(addr);
          llvm::Function *fn = B.GetInsertBlock()->getParent();
          llvm::BasicBlock *preBB = B.GetInsertBlock();
          llvm::BasicBlock *loopBB = llvm::BasicBlock::Create(Ctx, "mmio.wait", fn);
          llvm::BasicBlock *checkErrBB = llvm::BasicBlock::Create(Ctx, "mmio.wait.err", fn);
          llvm::BasicBlock *stepBB = llvm::BasicBlock::Create(Ctx, "mmio.wait.step", fn);
          llvm::BasicBlock *doneBB = llvm::BasicBlock::Create(Ctx, "mmio.wait.done", fn);
          B.CreateBr(loopBB);

          B.SetInsertPoint(loopBB);
          llvm::PHINode *rem = B.CreatePHI(i32Ty, 2, "rem");
          rem->addIncoming(timeout, preBB);
          llvm::Value *val = B.CreateLoad(accTy, ptr, true, "mmio_val");
          llvm::Value *matched = B.CreateICmpEQ(B.CreateAnd(val, mask), expected);
          B.CreateCondBr(matched, doneBB, checkErrBB);

          B.SetInsertPoint(checkErrBB);
          llvm::Value *hasErr = B.CreateICmpNE(B.CreateAnd(val, errMask),
                                               llvm::ConstantInt::get(accTy, 0));
          B.CreateCondBr(hasErr, doneBB, stepBB);

          B.SetInsertPoint(stepBB);
          llvm::Value *timedOut = B.CreateICmpEQ(rem, llvm::ConstantInt::get(i32Ty, 0));
          llvm::Value *nextRem = B.CreateSub(rem, llvm::ConstantInt::get(i32Ty, 1));
          rem->addIncoming(nextRem, stepBB);
          B.CreateCondBr(timedOut, doneBB, loopBB);

          B.SetInsertPoint(doneBB);
          llvm::PHINode *status = B.CreatePHI(i8Ty, 3, "wait_status");
          status->addIncoming(llvm::ConstantInt::get(i8Ty, 0), loopBB);      // OK
          status->addIncoming(llvm::ConstantInt::get(i8Ty, 32), checkErrBB); // IoError
          status->addIncoming(llvm::ConstantInt::get(i8Ty, 16), stepBB);     // Timeout
          state.recordStatus(status);
          outval = B.CreateICmpEQ(status, llvm::ConstantInt::get(i8Ty, 0), "wait_ok");
          outtype = llvm::Type::getInt1Ty(Ctx);
        }
      } else {
        LOG_ERROR() << "ERROR: unknown llvm::mmio sub-op: " << instr << std::endl;
        return {nullptr, std::nullopt};
      }
    } else if (instr.rfind("status set ", 0) == 0) {
      llvm::Type *i8Ty = llvm::Type::getInt8Ty(*state.TheContext);
      std::string op = instr.substr(11);
      op.erase(0, op.find_first_not_of(" \t"));
      size_t last = op.find_last_not_of(" \t\r\n");
      if (last != std::string::npos) {
        op.erase(last + 1);
      }
      llvm::Value *code = resolveOperand(op);
      if (code) {
        code = state.Builder->CreateZExtOrTrunc(code, i8Ty);
      } else {
        try {
          size_t used = 0;
          long long lit = std::stoll(op, &used, 0);
          if (used == op.size()) {
            code = llvm::ConstantInt::get(i8Ty, lit, false);
          }
        } catch (...) {
        }
      }
      if (!code) {
        LOG_ERROR() << "ERROR: llvm::status set needs an integer code: " << instr
                    << std::endl;
        return {nullptr, std::nullopt};
      }
      state.recordStatus(code);
      outval = code;
    } else if (instr.rfind("load volatile ", 0) == 0 ||
               instr.rfind("store volatile ", 0) == 0) {
      // Memory-mapped register access, for GPIO and other peripherals:
      //   "<out> = llvm::load volatile iN, <address>"
      //   "llvm::store volatile iN <value>, <address>"
      // The address is an integer and becomes a pointer through inttoptr, so
      // a constant address folds into a single instruction (sbi/cbi on AVR).
      const bool isStore = instr[0] == 's';
      std::string rest = instr.substr(isStore ? 15 : 14);
      auto trim = [](std::string s) {
        s.erase(0, s.find_first_not_of(" \t"));
        size_t last = s.find_last_not_of(" \t\r\n");
        s.erase(last == std::string::npos ? 0 : last + 1);
        return s;
      };
      rest = trim(rest);
      size_t typeEnd = rest.find_first_of(" \t,");
      std::string typeStr = rest.substr(0, typeEnd);
      unsigned bits = 0;
      if (typeStr.size() > 1 && typeStr[0] == 'i') {
        try {
          bits = static_cast<unsigned>(std::stoul(typeStr.substr(1)));
        } catch (...) {
          bits = 0;
        }
      }
      if (bits != 8 && bits != 16 && bits != 32 && bits != 64) {
        LOG_ERROR() << "ERROR: llvm::" << (isStore ? "store" : "load")
                    << " volatile needs a type of i8, i16, i32 or i64: "
                    << instr << std::endl;
        return {nullptr, std::nullopt};
      }
      llvm::Type *accessTy = llvm::Type::getIntNTy(*state.TheContext, bits);
      rest = typeEnd == std::string::npos ? std::string() : rest.substr(typeEnd);
      if (!rest.empty() && rest[0] == ',') {
        rest = rest.substr(1);
      }
      rest = trim(rest);

      // An operand is a token for an argument, or an integer literal.
      auto operand = [&](const std::string &text) -> llvm::Value * {
        std::string op = trim(text);
        if (auto *v = resolveOperand(op)) {
          return v;
        }
        try {
          size_t used = 0;
          long long literal = std::stoll(op, &used, 0);
          if (used == op.size()) {
            return llvm::ConstantInt::get(accessTy, literal, true);
          }
        } catch (...) {
        }
        return nullptr;
      };
      auto toPointer = [&](llvm::Value *address) -> llvm::Value * {
        if (address->getType()->isPointerTy()) {
          return address;
        }
        llvm::Type *intPtrTy =
            state.TheModule->getDataLayout().getIntPtrType(*state.TheContext);
        if (address->getType()->isFloatingPointTy()) {
          address = state.Builder->CreateFPToUI(address, intPtrTy);
        } else {
          address = state.Builder->CreateZExtOrTrunc(address, intPtrTy);
        }
        return state.Builder->CreateIntToPtr(
            address, llvm::PointerType::get(*state.TheContext, 0), "reg");
      };
      auto toAccessType = [&](llvm::Value *value) -> llvm::Value * {
        if (value->getType()->isFloatingPointTy()) {
          return state.Builder->CreateFPToUI(value, accessTy);
        }
        return state.Builder->CreateZExtOrTrunc(value, accessTy);
      };

      if (isStore) {
        size_t comma = rest.find(',');
        llvm::Value *value =
            comma == std::string::npos ? nullptr : operand(rest.substr(0, comma));
        llvm::Value *address =
            comma == std::string::npos ? nullptr : operand(rest.substr(comma + 1));
        if (!value || !address) {
          LOG_ERROR() << "ERROR: llvm::store volatile needs a value and an "
                         "address: "
                      << instr << std::endl;
          return {nullptr, std::nullopt};
        }
        outval = state.Builder->CreateStore(toAccessType(value),
                                            toPointer(address), true);
      } else {
        llvm::Value *address = operand(rest);
        if (!address) {
          LOG_ERROR() << "ERROR: llvm::load volatile needs an address: "
                      << instr << std::endl;
          return {nullptr, std::nullopt};
        }
        outval = state.Builder->CreateLoad(accessTy, toPointer(address), true,
                                           "regval");
        outtype = accessTy;
      }
    } else {
      size_t comma = instr.find(',');
      if (comma != std::string::npos) {
        std::string op1Str = instr.substr(0, comma);
        size_t lastSpace = op1Str.find_last_of(" \t");
        if (lastSpace != std::string::npos) {
          op1Str = op1Str.substr(lastSpace + 1);
        }

        std::string op2Str = instr.substr(comma + 1);
        op2Str.erase(0, op2Str.find_first_not_of(" \t"));
        op2Str.erase(op2Str.find_last_not_of(" \t\r\n") + 1);

        lhs = resolveOperand(op1Str);
        rhs = resolveOperand(op2Str);

        if (!rhs && lhs) {
          rhs = parseLiteral(op2Str, lhs->getType());
        }
        if (!lhs && rhs) {
          lhs = parseLiteral(op1Str, rhs->getType());
        }
      } else {
        size_t lastSpace = instr.find_last_of(" \t");
        if (lastSpace != std::string::npos) {
          std::string opStr = instr.substr(lastSpace + 1);
          lhs = resolveOperand(opStr);
        }
        if (!lhs) {
          lhs = CallArgs.size() > 0 ? CallArgs[0].first : nullptr;
        }
        rhs = CallArgs.size() > 1 ? CallArgs[1].first : nullptr;
      }

      if (lhs && rhs) {
        if (lhs->getType()->isIntegerTy() && rhs->getType()->isIntegerTy()) {
          // If both are integers, match bitwidths and use the integer version of the platform instruction
          unsigned lBits = lhs->getType()->getIntegerBitWidth();
          unsigned rBits = rhs->getType()->getIntegerBitWidth();
          if (lBits < rBits) {
            lhs = state.Builder->CreateIntCast(lhs, rhs->getType(), true, "intcast");
          } else if (rBits < lBits) {
            rhs = state.Builder->CreateIntCast(rhs, lhs->getType(), true, "intcast");
          }

          if (instr.rfind("fcmp ogt", 0) == 0 || instr.rfind("fcmp ugt", 0) == 0) {
            instr = "icmp sgt" + instr.substr(8);
          } else if (instr.rfind("fcmp oge", 0) == 0 || instr.rfind("fcmp uge", 0) == 0) {
            instr = "icmp sge" + instr.substr(8);
          } else if (instr.rfind("fcmp olt", 0) == 0 || instr.rfind("fcmp ult", 0) == 0) {
            instr = "icmp slt" + instr.substr(8);
          } else if (instr.rfind("fcmp ole", 0) == 0 || instr.rfind("fcmp ule", 0) == 0) {
            instr = "icmp sle" + instr.substr(8);
          } else if (instr.rfind("fcmp oeq", 0) == 0 || instr.rfind("fcmp ueq", 0) == 0) {
            instr = "icmp eq" + instr.substr(8);
          } else if (instr.rfind("fcmp one", 0) == 0 || instr.rfind("fcmp une", 0) == 0) {
            instr = "icmp ne" + instr.substr(8);
          } else if (instr.rfind("fadd", 0) == 0) {
            instr = "add" + instr.substr(4);
          } else if (instr.rfind("fsub", 0) == 0) {
            instr = "sub" + instr.substr(4);
          } else if (instr.rfind("fmul", 0) == 0) {
            instr = "mul" + instr.substr(4);
          } else if (instr.rfind("fdiv", 0) == 0) {
            instr = "sdiv" + instr.substr(4);
          } else if (instr.rfind("frem", 0) == 0) {
            instr = "srem" + instr.substr(4);
          }
        } else {
          // Both floating point (operands converted to Real on the way in):
          // the float version of an integer instruction
          if (lhs->getType()->isFloatingPointTy() &&
              rhs->getType()->isFloatingPointTy()) {
            static const std::pair<const char *, const char *> toFloat[] = {
                {"icmp sgt", "fcmp ogt"}, {"icmp ugt", "fcmp ogt"},
                {"icmp sge", "fcmp oge"}, {"icmp uge", "fcmp oge"},
                {"icmp slt", "fcmp olt"}, {"icmp ult", "fcmp olt"},
                {"icmp sle", "fcmp ole"}, {"icmp ule", "fcmp ole"},
                {"icmp eq", "fcmp oeq"},  {"icmp ne", "fcmp one"},
                {"add", "fadd"},          {"sub", "fsub"},
                {"mul", "fmul"},          {"sdiv", "fdiv"},
                {"udiv", "fdiv"},         {"srem", "frem"},
                {"urem", "frem"}};
            for (const auto &[from, to] : toFloat) {
              const size_t length = std::strlen(from);
              if (instr.compare(0, length, from) == 0 &&
                  (instr.size() == length || instr[length] == ' ')) {
                instr = to + instr.substr(length);
                break;
              }
            }
          }
          bool isFloatOp = (instr.rfind("fcmp", 0) == 0 ||
                            instr.rfind("fadd", 0) == 0 ||
                            instr.rfind("fsub", 0) == 0 ||
                            instr.rfind("fmul", 0) == 0 ||
                            instr.rfind("fdiv", 0) == 0 ||
                            instr.rfind("frem", 0) == 0);
          if (isFloatOp) {
            if (lhs->getType()->isIntegerTy() && rhs->getType()->isFloatingPointTy()) {
              lhs = state.Builder->CreateSIToFP(lhs, rhs->getType(), "sitofp");
            } else if (rhs->getType()->isIntegerTy() && lhs->getType()->isFloatingPointTy()) {
              rhs = state.Builder->CreateSIToFP(rhs, lhs->getType(), "sitofp");
            } else if (lhs->getType() != rhs->getType()) {
              if (lhs->getType()->isFloatTy() && rhs->getType()->isDoubleTy()) {
                lhs = state.Builder->CreateFPExt(lhs, rhs->getType(), "fpext");
              } else if (rhs->getType()->isFloatTy() && lhs->getType()->isDoubleTy()) {
                rhs = state.Builder->CreateFPExt(rhs, lhs->getType(), "fpext");
              }
            }
          } else {
            if (lhs->getType()->isFloatingPointTy() && rhs->getType()->isIntegerTy()) {
              lhs = state.Builder->CreateFPToSI(lhs, rhs->getType(), "fptosi");
            } else if (rhs->getType()->isFloatingPointTy() && lhs->getType()->isIntegerTy()) {
              rhs = state.Builder->CreateFPToSI(rhs, lhs->getType(), "fptosi");
            }
          }
        }
      }

      if (instr.rfind("icmp sgt", 0) == 0) {
      outval = state.Builder->CreateICmpSGT(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp sge", 0) == 0) {
      outval = state.Builder->CreateICmpSGE(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp slt", 0) == 0) {
      outval = state.Builder->CreateICmpSLT(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp sle", 0) == 0) {
      outval = state.Builder->CreateICmpSLE(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp eq", 0) == 0) {
      outval = state.Builder->CreateICmpEQ(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp ne", 0) == 0) {
      outval = state.Builder->CreateICmpNE(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp ugt", 0) == 0) {
      outval = state.Builder->CreateICmpUGT(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp uge", 0) == 0) {
      outval = state.Builder->CreateICmpUGE(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp ult", 0) == 0) {
      outval = state.Builder->CreateICmpULT(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("icmp ule", 0) == 0) {
      outval = state.Builder->CreateICmpULE(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("fcmp ogt", 0) == 0) {
      outval = state.Builder->CreateFCmpOGT(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("fcmp oge", 0) == 0) {
      outval = state.Builder->CreateFCmpOGE(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("fcmp olt", 0) == 0) {
      outval = state.Builder->CreateFCmpOLT(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("fcmp ole", 0) == 0) {
      outval = state.Builder->CreateFCmpOLE(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("fcmp oeq", 0) == 0) {
      outval = state.Builder->CreateFCmpOEQ(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("fcmp one", 0) == 0) {
      outval = state.Builder->CreateFCmpONE(lhs, rhs);
      outtype = llvm::Type::getInt1Ty(*state.TheContext);
    } else if (instr.rfind("add", 0) == 0) {
      outval = state.Builder->CreateAdd(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("fadd", 0) == 0) {
      outval = state.Builder->CreateFAdd(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("sub", 0) == 0) {
      outval = state.Builder->CreateSub(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("fsub", 0) == 0) {
      outval = state.Builder->CreateFSub(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("mul", 0) == 0) {
      outval = state.Builder->CreateMul(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("fmul", 0) == 0) {
      outval = state.Builder->CreateFMul(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("sdiv", 0) == 0) {
      outval = state.Builder->CreateSDiv(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("udiv", 0) == 0) {
      outval = state.Builder->CreateUDiv(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("fdiv", 0) == 0) {
      outval = state.Builder->CreateFDiv(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("srem", 0) == 0) {
      outval = state.Builder->CreateSRem(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("urem", 0) == 0) {
      outval = state.Builder->CreateURem(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("frem", 0) == 0) {
      outval = state.Builder->CreateFRem(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("shl", 0) == 0) {
      outval = state.Builder->CreateShl(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("lshr", 0) == 0) {
      outval = state.Builder->CreateLShr(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("ashr", 0) == 0) {
      outval = state.Builder->CreateAShr(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("not", 0) == 0) {
      outval = state.Builder->CreateNot(lhs);
      outtype = lhs->getType();
    } else if (instr.rfind("nand", 0) == 0) {
      outval = state.Builder->CreateNot(state.Builder->CreateAnd(lhs, rhs));
      outtype = lhs->getType();
    } else if (instr.rfind("nor", 0) == 0) {
      outval = state.Builder->CreateNot(state.Builder->CreateOr(lhs, rhs));
      outtype = lhs->getType();
    } else if (instr.rfind("and", 0) == 0) {
      outval = state.Builder->CreateAnd(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("or", 0) == 0) {
      outval = state.Builder->CreateOr(lhs, rhs);
      outtype = lhs->getType();
    } else if (instr.rfind("xor", 0) == 0) {
      outval = state.Builder->CreateXor(lhs, rhs);
      outtype = lhs->getType();
    } else {
      LOG_ERROR() << "ERROR: unknown llvm:: instruction: " << instr
                  << std::endl;
      assert(0 == 1);
    }
  }

  } else if (substituted.find('@') != std::string::npos) {
    // External C function call: "@funcName"
    size_t atPos = substituted.find('@');
    size_t endPos = substituted.find_first_of("( \t\r\n", atPos);
    std::string funcName = substituted.substr(
        atPos + 1, (endPos == std::string::npos) ? std::string::npos
                                                 : endPos - (atPos + 1));

    std::vector<llvm::Type *> argTypes;
    std::vector<llvm::Value *> argVals;

    size_t openParen = substituted.find('(', atPos);
    size_t closeParen = substituted.find(')', openParen);

    if (openParen != std::string::npos && closeParen != std::string::npos) {
      std::string argsStr =
          substituted.substr(openParen + 1, closeParen - openParen - 1);

      auto resolveOperand = [&](const std::string &opStr) -> llvm::Value * {
        std::string cleanOp = opStr;
        cleanOp.erase(0, cleanOp.find_first_not_of(" \t"));
        cleanOp.erase(cleanOp.find_last_not_of(" \t\r\n") + 1);
        size_t remainingSpace;
        do {
          remainingSpace = cleanOp.find_first_of(" ");
          // Remove type name to isolate variable if type present
          cleanOp.erase(0, remainingSpace + 1);
        } while (remainingSpace != std::string::npos);
        if (cleanOp.empty())
          return nullptr;

        for (size_t i = 0; i < inTokens.size(); ++i) {
          if (cleanOp == inTokens[i]) {
            return CallArgs[i].first;
          }
        }
        for (size_t i = 0; i < outTokens.size(); ++i) {
          if (cleanOp == outTokens[i]) {
            if (outArgStart + i < CallArgs.size()) {
              return CallArgs[outArgStart + i].first;
            }
          }
        }

        try {
          if (cleanOp.find('.') != std::string::npos) {
            return llvm::ConstantFP::get(*state.TheContext,
                                         llvm::APFloat(std::stod(cleanOp)));
          } else {
            return llvm::ConstantInt::get(*state.TheContext,
                                          llvm::APInt(32, std::stoi(cleanOp)));
          }
        } catch (...) {
        }

        return nullptr;
      };

      size_t start = 0;
      while (start < argsStr.length()) {
        size_t comma = argsStr.find(',', start);
        if (comma == std::string::npos) {
          comma = argsStr.length();
        }
        std::string argStr = argsStr.substr(start, comma - start);
        llvm::Value *val = resolveOperand(argStr);
        if (val) {
          argVals.push_back(val);
          argTypes.push_back(val->getType());
        }
        start = comma + 1;
      }
    } else {
      for (unsigned i = 0; i < inArgCount && i < CallArgs.size(); ++i) {
        argVals.push_back(CallArgs[i].first);
        argTypes.push_back(CallArgs[i].first->getType());
      }
    }

    llvm::Type *retType = llvm::Type::getInt32Ty(*state.TheContext);
    if (substituted.find("void") != std::string::npos) {
      retType = llvm::Type::getVoidTy(*state.TheContext);
    }

    llvm::Function *CalleeF = state.TheModule->getFunction(funcName);
    if (!CalleeF) {
      llvm::FunctionType *FT =
          llvm::FunctionType::get(retType, argTypes, false);
      CalleeF = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                       funcName, *state.TheModule);
    }

    outval = state.Builder->CreateCall(CalleeF, argVals,
                                       retType->isVoidTy() ? "" : funcName);
    if (!retType->isVoidTy()) {
      outtype = retType;
    }

  } else {
    LOG_ERROR() << "ERROR: unrecognised command format: " << substituted
                << std::endl;
    assert(0 == 1);
  }

  // Nothing assigns an intermediate, so its result is stored here. Any other
  // destination is assigned from the value returned.
  auto *outVar = OutArgs.empty()
                     ? nullptr
                     : dynamic_cast<VariableExprAST *>(OutArgs[0].get());
  if (outval && outVar && outVar->isIntermediate) {
    auto [storage, storageType] = outVar->codegen(state);
    if (storage && storage->getType()->isPointerTy() &&
        storageType.has_value() && storageType.value()) {
      state.Builder->CreateStore(
          convertScalar(state, outval, storageType.value()), storage);
    }
  }

  return {outval, outtype};
}

bool CallExprAST::writesTo(const std::string &varName) const {
  for (const auto &out : OutArgs) {
    if (auto *varExpr = dynamic_cast<VariableExprAST *>(out.get())) {
      if (varExpr->getName() == varName)
        return true;
    }
  }
  for (const auto &ext : ExternalArgs) {
    if (auto *varExpr = dynamic_cast<VariableExprAST *>(ext.get())) {
      if (varExpr->getName() == varName)
        return true;
    }
  }
  return false;
}

bool LLVMCommandAST::writesTo(const std::string &varName) const {
  for (const auto &out : OutArgs) {
    if (auto *varExpr = dynamic_cast<VariableExprAST *>(out.get())) {
      if (varExpr->getName() == varName)
        return true;
    }
  }
  return false;
}

void CallExprAST::collectReferencedVars(std::set<std::string> &readVars,
                                        std::set<std::string> &writeVars,
                                        std::set<std::string> &portProps) const {
  for (const auto &out : OutArgs) {
    if (auto *varOut = dynamic_cast<VariableExprAST *>(out.get())) {
      writeVars.insert(varOut->getName());
      for (const auto &idx : varOut->getIndices()) {
        if (std::holds_alternative<std::string>(idx)) {
          readVars.insert(std::get<std::string>(idx));
        }
      }
    } else if (out) {
      out->collectReferencedVars(readVars, writeVars, portProps);
    }
  }
  for (const auto &group :
       {&InArgs, &PropertyArgs, &InternalArgs, &ExternalArgs, &PortPropArgs}) {
    for (const auto &arg : *group) {
      if (arg) {
        arg->collectReferencedVars(readVars, writeVars, portProps);
      }
    }
  }
}

void LLVMCommandAST::collectReferencedVars(
    std::set<std::string> &readVars, std::set<std::string> &writeVars,
    std::set<std::string> &portProps) const {
  for (const auto &out : OutArgs) {
    if (auto *varOut = dynamic_cast<VariableExprAST *>(out.get())) {
      writeVars.insert(varOut->getName());
      for (const auto &idx : varOut->getIndices()) {
        if (std::holds_alternative<std::string>(idx)) {
          readVars.insert(std::get<std::string>(idx));
        }
      }
    } else if (out) {
      out->collectReferencedVars(readVars, writeVars, portProps);
    }
  }
  for (const auto &group : {&InArgs, &ExternalArgs, &PortPropArgs}) {
    for (const auto &arg : *group) {
      if (arg) {
        arg->collectReferencedVars(readVars, writeVars, portProps);
      }
    }
  }
}
