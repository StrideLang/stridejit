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

#ifndef FUNCTIONAST_HPP
#define FUNCTIONAST_HPP

#include "stride/stridejit/exprast.hpp"

// From stride parser
#include "stride/parser/declarationnode.h"

namespace llvm {
class Type;
class Function;
} // namespace llvm

namespace strd {
class StrideCompiler;

struct PrototypeArg {
  std::string name;
  llvm::Type *llvmType;
  std::string property; // If port property, this is not empty
  DefaultVariant defaultValue;
  // How many elements an array has, when its declaration says: the argument
  // is only a pointer, so its indices can't be checked without this. 0 for
  // anything else.
  uint64_t arraySize = 0;
  // The argument that brings the size instead, for an array as large as what
  // is connected to its port: "InputPort_size" for Input[InputPort.size]
  std::string arraySizeArgument = {};
};

enum class CallableType {
  Module,
  Reaction,
  Loop,
  External,
  DomainFunction,
  LLVMCommand
};

// What a callable is, for log messages: "module", "reaction", ...
inline const char *callableTypeName(CallableType type) {
  switch (type) {
  case CallableType::Module:
    return "module";
  case CallableType::Reaction:
    return "reaction";
  case CallableType::Loop:
    return "loop";
  case CallableType::External:
    return "external";
  case CallableType::DomainFunction:
    return "domain function";
  case CallableType::LLVMCommand:
    return "llvm command";
  }
  return "callable";
}

/// PrototypeAST - This class represents the "prototype" for a function,
/// which captures its name, and its argument names (thus implicitly the number
/// of arguments the function takes).
///
class PrototypeAST {
  std::string Name;
  std::vector<PrototypeArg> InArgs;
  std::vector<PrototypeArg> OutArgs;
  std::vector<PrototypeArg>
      InternalPersistentArgs;             // For internal scope variables.
  std::vector<PrototypeArg> PropertyArgs; // For property variables.
  std::vector<PrototypeArg>
      ExternalArgs; // For upper scope in reactions and loops
  std::vector<PrototypeArg> UsedPortProperties;
  bool IsOperator;
  unsigned Precedence; // Precedence if a binary op.

public:
  PrototypeAST(const std::string &Name, std::vector<PrototypeArg> OutArgs,
               std::vector<PrototypeArg> InArgs,
               std::vector<PrototypeArg> InternalArgs,
               std::vector<PrototypeArg> PropertyArgs,
               std::vector<PrototypeArg> ExternalArgs,
               std::vector<PrototypeArg> UsedPortProperties,
               bool IsOperator = false, unsigned Prec = 0)
      : Name(Name), InArgs(InArgs), OutArgs(OutArgs),
        InternalPersistentArgs(InternalArgs), PropertyArgs(PropertyArgs),
        ExternalArgs(ExternalArgs), UsedPortProperties(UsedPortProperties) {}

  llvm::Function *codegen(StrideCompiler &state);
  const std::string &getName() const { return Name; }
  bool isUnaryOp() const { return IsOperator && InArgs.size() == 1; }
  bool isBinaryOp() const { return IsOperator && InArgs.size() == 2; }
  char getOperatorName() const;
  unsigned getBinaryPrecedence() const { return Precedence; }

  // Each argument's type: what its pointer points to, so an array whose size
  // is known has an array type
  std::vector<llvm::Type *> getUsedArgsTypes() const;
  // The same arguments, in order
  std::vector<const PrototypeArg *> getUsedArgs() const;
  const std::vector<PrototypeArg> &getInArgs() const { return InArgs; }
  const std::vector<PrototypeArg> &getOutArgs() const { return OutArgs; }
  const std::vector<PrototypeArg> &getPropertyArgs() const {
    return PropertyArgs;
  }
  std::vector<PrototypeArg> getExternalArgs() const;
  std::vector<PrototypeArg> getInternalArgs() const;

  CallableType callType; // Set by parent FunctionAST before codegen()
  std::vector<PrototypeArg> getUsedMemberAccesses() const;
};

class FunctionAST {
  std::unique_ptr<PrototypeAST> Proto;
  std::vector<std::unique_ptr<ExprAST>> Body;

public:
  FunctionAST(std::unique_ptr<PrototypeAST> Proto,
              std::unique_ptr<ExprAST> Body);
  FunctionAST(std::unique_ptr<PrototypeAST> Proto,
              std::vector<std::unique_ptr<ExprAST>> Body);

  const PrototypeAST &getProto() const;

  const std::string &getName() const;
  llvm::Function *codegen(StrideCompiler &state);

  std::vector<llvm::Function *> externalFunctions;
  std::vector<std::shared_ptr<strd::DeclarationNode>> internalVariables;
  std::string terminateWhenName;
  // A loop's onTermination trigger: written on when the loop ends
  std::string onTerminationName;

  CallableType callType;
  bool hasState{false};
  ASTNode funcInstance{nullptr};

  int line{-1};
  int column{-1};
  std::string relativeFilename;
  std::string absoluteFilename;
  std::string displayName;

private:
  void allocateInternalVariables(StrideCompiler &state,
                                 llvm::Function *TheFunction);
};

/// CallExprAST - Expression class for function calls.
class CallExprAST : public ExprAST {
protected:
  std::string Callee;

public:
  CallExprAST(const std::string &Callee,
              std::vector<std::unique_ptr<ExprAST>> OutArgs,
              std::vector<std::unique_ptr<ExprAST>> InArgs,
              std::vector<std::unique_ptr<ExprAST>> PropertyArgs,
              std::vector<std::unique_ptr<ExprAST>> InternalArgs,
              std::vector<std::unique_ptr<ExprAST>> ExternalArgs,
              std::vector<std::unique_ptr<ExprAST>> PortPropArgs,
              std::vector<llvm::Type *> OutArgsDataType,
              std::vector<llvm::Type *> InArgsDataType,
              std::vector<llvm::Type *> PropertyArgsDataType,
              std::string instanceName)
      : Callee(Callee), OutArgs(std::move(OutArgs)), InArgs(std::move(InArgs)),
        PropertyArgs(std::move(PropertyArgs)),
        InternalArgs(std::move(InternalArgs)),
        OutArgsDataType(std::move(OutArgsDataType)),
        InArgsDataType(std::move(InArgsDataType)),
        PropertyArgsDataType(std::move(PropertyArgsDataType)),
        ExternalArgs(std::move(ExternalArgs)),
        PortPropArgs(std::move(PortPropArgs)), instanceName(instanceName) {}

  const std::string &getCallee() const { return Callee; }

  std::pair<llvm::Value *, std::optional<llvm::Type *>>
  codegen(StrideCompiler &state) override;

  bool writesTo(const std::string &varName) const override;
  void collectReferencedVars(std::set<std::string> &readVars,
                             std::set<std::string> &writeVars,
                             std::set<std::string> &portProps) const override;

  CallableType callType;
  bool calleeNeedsState{false};
  ASTNode funcInstance{nullptr};

  std::vector<std::unique_ptr<ExprAST>> OutArgs;
  std::vector<std::unique_ptr<ExprAST>> InArgs;
  std::vector<std::unique_ptr<ExprAST>> PropertyArgs;
  std::vector<std::unique_ptr<ExprAST>> InternalArgs;
  std::vector<llvm::Type *> OutArgsDataType;
  std::vector<llvm::Type *> InArgsDataType;
  std::vector<llvm::Type *> PropertyArgsDataType;
  std::vector<std::unique_ptr<ExprAST>> ExternalArgs;
  std::vector<std::unique_ptr<ExprAST>> PortPropArgs;
  std::string instanceName;
  std::unique_ptr<ExprAST> ret;
};

class LLVMCommandAST : public ExprAST {
protected:
public:
  LLVMCommandAST(const std::string &command,
                 std::vector<std::unique_ptr<ExprAST>> OutArgs,
                 std::vector<std::unique_ptr<ExprAST>> InArgs,
                 std::vector<std::unique_ptr<ExprAST>> ExternalArgs,
                 std::vector<std::unique_ptr<ExprAST>> PortPropArgs)
      : command(command), InArgs(std::move(InArgs)),
        OutArgs(std::move(OutArgs)), ExternalArgs(std::move(ExternalArgs)),
        PortPropArgs(std::move(PortPropArgs)) {}

  std::pair<llvm::Value *, std::optional<llvm::Type *>>
  codegen(StrideCompiler &state) override;

  bool writesTo(const std::string &varName) const override;
  void collectReferencedVars(std::set<std::string> &readVars,
                             std::set<std::string> &writeVars,
                             std::set<std::string> &portProps) const override;

  std::string command;
  std::vector<std::unique_ptr<ExprAST>> InArgs;
  std::vector<std::unique_ptr<ExprAST>> OutArgs;
  std::vector<std::unique_ptr<ExprAST>> ExternalArgs;
  std::vector<std::unique_ptr<ExprAST>> PortPropArgs;
  // Type of the output, for an intermediate the call has to create
  std::vector<llvm::Type *> OutArgsDataType;
  // Data types of the platformModule inputs, e.g. "Int". Arguments are
  // converted to them before substitution in the command.
  std::vector<std::string> InArgDataTypes;
  std::unique_ptr<ExprAST> ret;

private:
  std::string substituteTokens(const std::string &processingTemplate,
                               const std::vector<std::string> &inTokens,
                               const std::vector<std::string> &outTokens = {},
                               const std::string &arrayIndexStr = "0");
};

// How many characters of scratch a String result with new characters needs.
// kind is the platform module's resultSize: "sum" (the inputs' sizes added
// up), "format" (the template plus each value's widest text) or "repeat"
// (the input's size times a constant count). Capped by the destination's
// maxSize when the result goes straight into a String, and by the default
// String size when the bound is unknown.
struct StringResultBound {
  uint64_t bytes{0};                 // scratch to reserve
  std::optional<uint64_t> bound;     // the most the result can be, if known
  std::optional<uint64_t> destination; // the String's maxSize it goes into
  // The result always fits: no status needs recording for it
  bool cannotTruncate() const {
    return bound && destination && *bound <= *destination;
  }
  // The result can be cut off, and the compiler can say by how much
  bool mayTruncate() const {
    return bound && destination && *bound > *destination;
  }
};
StringResultBound
stringResultBound(StrideCompiler &state, const std::string &kind,
                  const std::vector<std::unique_ptr<ExprAST>> &inputs,
                  const std::vector<std::unique_ptr<ExprAST>> &properties,
                  const std::vector<std::unique_ptr<ExprAST>> &outputs);
// Reports a result that can be cut off (a warning with the sizes) or whose
// bound is unknown (a note), at the call's location. In strict mode both are
// errors, counted in state.strictErrors.
void reportStringResultBound(StrideCompiler &state,
                             const StringResultBound &result,
                             const std::string &callee,
                             const std::string &destination,
                             const std::string &file, int line, int column);

} // namespace strd

#endif // FUNCTIONAST_HPP
