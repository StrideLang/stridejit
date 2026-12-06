/*
    Stride is licensed under the terms of the GNU Affero General Public License
   version 3.

    Copyright (C) 2022-2026 Andres Cabrera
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

    Author: Andres Cabrera
*/

#ifndef STRIDEGENERATOR_HPP
#define STRIDEGENERATOR_HPP

#include <map>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "stride/stridejit/exprast.hpp"
#include "stride/stridejit/statemachine.hpp"
#include "stride/stridejit/stridecompiler.hpp"

// llvm
namespace llvm {
class Function;
}

namespace strd {
// Stride
class StreamNode;
class FunctionNode;
class AST;
using ASTNode = std::shared_ptr<AST>;
class DeclarationNode;
using ScopeStack = std::vector<std::pair<ASTNode, std::vector<ASTNode>>>;

// StrideJIT
class FunctionAST;
class StrideCompiler;

class StrideGenerator {
public:
  struct DomainCode {
    std::vector<std::unique_ptr<ExprAST>> expr;
    std::vector<std::unique_ptr<ExprAST>> resetExpr;
    std::vector<std::unique_ptr<FunctionAST>> functions;
    std::vector<llvm::Function *> externalFunctions;
    std::vector<ASTNode> readVariables;
    std::vector<ASTNode> writeVariables;
  };

  struct GeneratedIRCode {
    std::map<std::string, std::vector<std::unique_ptr<ExprAST>>>
        domainGeneratedCode;
    std::vector<DomainArg> domainArgs;
    std::vector<std::shared_ptr<DeclarationNode>> GlobalSignals;
    struct StateMachineInitInfo {
      std::string activeStateVarName;
      std::string isEnteredVarName;
      int initialStateId;
    };
    std::map<std::string, std::vector<StateMachineInitInfo>>
        stateMachinesByDomain;
    std::map<std::string, std::vector<std::unique_ptr<ExprAST>>>
        literalModuleResetCalls;
  };

  struct ArgGroup {
    std::vector<std::unique_ptr<ExprAST>> args;
    std::vector<llvm::Type *> argTypes;
  };

  struct FunctionArgs {
    ArgGroup MainIn;
    ArgGroup MainOut;
    ArgGroup Properties; // Property IO
    ArgGroup Internal;
    ArgGroup External;
  };

  using GeneratedCode = std::map<std::string, DomainCode>;

  static void compile(ASTNode tree, ScopeStack &scope, StrideCompiler &state);
  // A domain whose rate is a runtime setting (its rate names a
  // resourceConfiguration with runtime: on): the setting's name, else empty
  static std::string runtimeRateSetting(const std::string &domain,
                                        const ASTNode &tree);
  // __stride_rate_<Domain>, the rate such a domain runs at, made on first
  // use with defaultRate
  static llvm::GlobalVariable *domainRateVariable(const std::string &domain,
                                                  double defaultRate,
                                                  StrideCompiler &state);
  // <Domain>_load: runs the domain's onLoad streams once per program, the
  // first time it is called; <Domain>_init calls it first
  static void generateLoadFunction(const std::string &domainName,
                                   ASTNode tree, StrideCompiler &state);
  // A function with no arguments and no state that runs streams in the root
  // scope: they can use constants and other module globals, not a domain's
  // blocks. frameworkScope holds the framework's platform modules when they
  // are not in the tree (such as Equal@Int_Bool, which overrides a module).
  // Returns nullptr if it cannot be compiled.
  static llvm::Function *
  generateStreamsFunction(const std::string &name,
                          const std::vector<ASTNode> &streams, ASTNode tree,
                          StrideCompiler &state,
                          std::shared_ptr<DeclarationNode> owner,
                          const std::string &displayName,
                          const std::vector<ASTNode> *frameworkScope = nullptr);

  static std::vector<std::unique_ptr<ExprAST>>
  generateStreamsForNodes(const std::vector<ASTNode> &nodes, ScopeStack scope,
                          StrideCompiler &state,
                          const std::string &targetDomain);

  static void processStateStreams(StateMachine &sm,
                                  std::shared_ptr<DeclarationNode> stateNode,
                                  ScopeStack scope, ASTNode tree,
                                  StrideCompiler &state,
                                  const std::string &domainName);

  static GeneratedIRCode generateCodeForTree(ASTNode tree, ScopeStack &scope,
                                             StrideCompiler &state);

  static std::unique_ptr<ExprAST> createExpr(ASTNode node);

  // Returns nullptr if the function was already generated. symbolName (if
  // given) receives the name to call it by, which is mangled for
  // polymorphic callables.
  static std::unique_ptr<FunctionAST>
  createFunctionDeclaration(std::shared_ptr<DeclarationNode> funcDecl,
                            std::shared_ptr<FunctionNode> funcInstance,
                            ASTNode tree, ScopeStack *scope,
                            StrideCompiler &state,
                            std::string *symbolName = nullptr);

  // True for modules and loops whose block types come from their ports
  // (e.g. `type: OutputPort.type`). Each type signature gets its own
  // generated function.
  static bool isPolymorphicCallable(std::shared_ptr<DeclarationNode> funcDecl);

  static std::unique_ptr<FunctionAST>
  generateStandaloneFunction(std::shared_ptr<DeclarationNode> funcDecl,
                             ASTNode tree, ScopeStack &scope,
                             StrideCompiler &state);

  static std::unique_ptr<FunctionAST>
  generateStandaloneFunction(const std::string &funcName, ASTNode tree,
                             ScopeStack &scope, StrideCompiler &state);

  static void generateInvoker(llvm::Function *TheFunction,
                              StrideCompiler &state);

  static void
  generatePlatformFunctionSignature(std::shared_ptr<DeclarationNode> decl,
                                    std::vector<ASTNode> &frameworkScope,
                                    StrideCompiler &state);

  static GeneratedCode createStreamCode(std::shared_ptr<StreamNode> stream,
                                        ASTNode tree, ScopeStack &scope,
                                        StrideCompiler &state,
                                        bool wrapMultiRate = true);

private:
  static bool
  processPreviousFunction(std::shared_ptr<FunctionNode> prevFuncCall,
                          std::shared_ptr<DeclarationNode> decl,
                          std::unique_ptr<ExprAST> currentExpr,
                          StrideGenerator::GeneratedCode &generated,
                          std::string domainName, const ScopeStack &scope,
                          ASTNode tree, StrideCompiler &state);

  static void setTypeCastMetadata(ASTNode node, ExprAST *V);

  static void collectInputArgs(FunctionArgs &args,
                               CodeAnalysis::TypeTree *typeTree,
                               StrideCompiler &state,
                               std::vector<std::unique_ptr<ExprAST>> &exprs,
                               ScopeStack &scope, ASTNode tree,
                               std::shared_ptr<DeclarationNode> funcDecl,
                               std::shared_ptr<FunctionNode> func,
                               ASTNode prev = nullptr);

  static void collectPropertyArgs(FunctionArgs &args,
                                  CodeAnalysis::TypeTree *typeTree,
                                  StrideCompiler &state,
                                  std::vector<std::unique_ptr<ExprAST>> &exprs,
                                  ScopeStack &scope, ASTNode tree,
                                  std::shared_ptr<DeclarationNode> funcDecl,
                                  std::shared_ptr<FunctionNode> func);

  static bool resolveIOParamsFromDefinition(
      std::shared_ptr<DeclarationNode> funcDecl,
      std::shared_ptr<FunctionNode> funcInstance, ASTNode tree,
      ScopeStack &functionScope, StrideCompiler &state,
      std::vector<PrototypeArg> &InParams, std::vector<PrototypeArg> &OutParams,
      std::vector<PrototypeArg> &InternalParams,
      std::vector<PrototypeArg> &InternalPersistentParams,
      std::vector<PrototypeArg> &PropertyParams,
      std::vector<PrototypeArg> &ExternalParams,
      std::vector<std::shared_ptr<DeclarationNode>> &usedInternalVariables);

  // helper functions
  static DefaultVariant getDefaultValue(std::shared_ptr<DeclarationNode> decl,
                                        StrideCompiler &state);
};
} // namespace strd

#endif // STRIDEGENERATOR_HPP
