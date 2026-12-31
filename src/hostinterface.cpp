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

#include "stride/stridejit/hostinterface.hpp"

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Module.h"

#include "stride/parser/declarationnode.h"
#include "stride/utils/astquery.h"
#include "stride/utils/logger.h"

#include <cstdio>
#include <map>
#include <set>
#include <sstream>

namespace strd {

namespace {

const char *const kLoad = "_load";
const char *const kInit = "_init";
const char *const kReset = "_reset";
const char *const kProcess = "_process";

// The C type of a scalar, or "" when C has none
std::string cTypeName(llvm::Type *type, StrideCompiler &state) {
  auto stringType = state.typesMap.find(DataTypes::String);
  if (stringType != state.typesMap.end() && type == stringType->second) {
    return "StrideStringView";
  }
  if (type->isIntegerTy(1)) {
    return "bool";
  }
  for (unsigned bits : {8u, 16u, 32u, 64u}) {
    if (type->isIntegerTy(bits)) {
      return "int" + std::to_string(bits) + "_t";
    }
  }
  if (type->isFloatTy()) {
    return "float";
  }
  if (type->isDoubleTy()) {
    return "double";
  }
  return "";
}

// The declarations in one of the domain's lists (inputs, outputs), by name
std::map<std::string, std::shared_ptr<DeclarationNode>>
declaredIn(const std::shared_ptr<DeclarationNode> &decl,
              const std::string &property) {
  std::map<std::string, std::shared_ptr<DeclarationNode>> names;
  auto list = decl ? decl->getPropertyValue(property) : nullptr;
  if (!list) {
    return names;
  }
  for (const auto &child : list->getChildren()) {
    if (child->getNodeType() == AST::Declaration ||
        child->getNodeType() == AST::ArrayDeclaration) {
      auto entry = std::static_pointer_cast<DeclarationNode>(child);
      names[entry->getName()] = entry;
    }
  }
  return names;
}

llvm::Function *definedFunction(const std::string &name,
                                StrideCompiler &state) {
  auto *function =
      state.TheModule ? state.TheModule->getFunction(name) : nullptr;
  return function && !function->isDeclaration() ? function : nullptr;
}

void copyValue(llvm::IRBuilder<> &builder, const llvm::DataLayout &layout,
               llvm::Type *type, llvm::Value *to, llvm::Value *from) {
  if (type->isArrayTy()) {
    llvm::Type *element = type;
    while (element->isArrayTy()) {
      element = element->getArrayElementType();
    }
    const auto align = layout.getABITypeAlign(element);
    builder.CreateMemCpy(to, align, from, align,
                         layout.getTypeAllocSize(type));
    return;
  }
  builder.CreateStore(builder.CreateLoad(type, from), to);
}

} // namespace

HostDomain
HostInterface::describe(const std::string &domain,
                        const std::shared_ptr<DeclarationNode> &domainDecl,
                        StrideCompiler &state) {
  HostDomain out;
  out.name = domain;
  out.hasLoad = definedFunction(domain + kLoad, state) != nullptr;
  out.hasInit = definedFunction(domain + kInit, state) != nullptr;
  out.hasReset = definedFunction(domain + kReset, state) != nullptr;
  out.hasProcess = definedFunction(domain + kProcess, state) != nullptr;

  auto proto = state.FunctionProtos.find(domain + kProcess);
  if (proto == state.FunctionProtos.end() || !proto->second) {
    return out;
  }
  const auto inputs = declaredIn(domainDecl, "inputs");
  const auto outputs = declaredIn(domainDecl, "outputs");
  for (const auto &arg : proto->second->getExternalArgs()) {
    HostArgument host;
    host.name = arg.name;
    host.type = arg.llvmType;
    host.isOutput = outputs.count(arg.name) > 0;
    // The prototype has the type of an array's elements, not its size
    auto declared = (host.isOutput ? outputs : inputs).find(arg.name);
    if (declared != (host.isOutput ? outputs : inputs).end() &&
        declared->second->getNodeType() == AST::ArrayDeclaration &&
        host.type && !host.type->isArrayTy()) {
      const int size = ASTQuery::getEntityDeclaredSize(declared->second, {},
                                                       state.m_tree);
      if (size > 0) {
        host.type = llvm::ArrayType::get(host.type, size);
      } else if (out.unavailable.empty()) {
        out.unavailable = "the size of '" + arg.name + "' is not known";
      }
    }
    llvm::Type *element = host.type;
    while (element && element->isArrayTy()) {
      host.isArray = true;
      host.elements *= element->getArrayNumElements();
      element = element->getArrayElementType();
    }
    host.cType = element ? cTypeName(element, state) : "";
    if (host.cType.empty() && out.unavailable.empty()) {
      out.unavailable = "'" + arg.name + "' has a type with no C equivalent";
    }
    out.arguments.push_back(std::move(host));
  }
  return out;
}

std::string HostInterface::hostSymbol(const HostDomain &domain,
                                      const std::string &suffix) {
  // FNV-1a over what the caller and the object must agree on. The state is
  // not part of it: the host never sees it. Raise the version when the
  // meaning of the functions changes.
  std::string text = "1:" + domain.name;
  for (const auto &arg : domain.arguments) {
    text += "|" + std::string(arg.isOutput ? "out " : "in ") + arg.cType +
            " " + arg.name;
    if (arg.isArray) {
      text += "[" + std::to_string(arg.elements) + "]";
    }
  }
  uint64_t hash = 14695981039346656037ull;
  for (unsigned char c : text) {
    hash = (hash ^ c) * 1099511628211ull;
  }
  char hex[17];
  std::snprintf(hex, sizeof(hex), "%016llx",
                static_cast<unsigned long long>(hash));
  // The linker prints this name when the header and the object do not match
  return domain.name + suffix + "__stride_header_must_match_object_" + hex;
}

bool HostInterface::emit(const HostDomain &domain,
                         const llvm::DataLayout &layout,
                         StrideCompiler &state) {
  if (!state.TheModule || !state.TheContext || !domain.unavailable.empty()) {
    return false;
  }
  if (!domain.hasInit || !domain.hasProcess) {
    return false;
  }
  if (state.TheModule->getFunction(hostSymbol(domain, kProcess))) {
    return true;
  }
  auto &module = *state.TheModule;
  auto &ctx = *state.TheContext;
  auto *i8 = llvm::Type::getInt8Ty(ctx);
  auto *i32 = llvm::Type::getInt32Ty(ctx);
  auto *ptr = llvm::PointerType::get(ctx, 0);
  const std::string prefix = "__stride_host_" + domain.name;

  auto variable = [&](llvm::Type *type, llvm::Constant *value,
                      const std::string &name, bool constant = false) {
    return new llvm::GlobalVariable(module, type, constant,
                                    llvm::GlobalValue::InternalLinkage, value,
                                    name);
  };

  // The state block, when the domain's functions take one
  const size_t argumentCount = domain.arguments.size();
  const bool takesState =
      definedFunction(domain.name + kProcess, state)->arg_size() >
      argumentCount;
  const StrideCompiler::StateStructInfo *info = nullptr;
  llvm::GlobalVariable *stateBlock = nullptr;
  llvm::GlobalVariable *stateDefault = nullptr;
  if (takesState) {
    info = state.getStateStructInfo(domain.name);
    if (!info || !info->structType) {
      LOG_ERROR() << "No state layout for domain '" << domain.name
                  << "': it has no C interface" << std::endl;
      return false;
    }
    llvm::Constant *defaults =
        info->defaultConstant ? info->defaultConstant
                              : llvm::Constant::getNullValue(info->structType);
    stateBlock = variable(info->structType,
                          llvm::Constant::getNullValue(info->structType),
                          prefix + "_state");
    if (!defaults->isNullValue()) {
      stateDefault =
          variable(info->structType, defaults, prefix + "_default", true);
    }
  }
  auto *initialized = variable(i8, llvm::ConstantInt::get(i8, 0),
                               prefix + "_initialized");

  // An argument outside the state block: the domain's code reaches it through
  // the pointer it is given, on every call, so it needs memory of its own
  std::vector<llvm::GlobalVariable *> ownStorage(argumentCount, nullptr);
  for (size_t i = 0; i < argumentCount; ++i) {
    const auto &arg = domain.arguments[i];
    if (info && info->varIndices.count(arg.name)) {
      auto *field =
          info->structType->getElementType(info->varIndices.at(arg.name));
      if (field != arg.type) {
        LOG_ERROR() << "'" << arg.name << "' of domain '" << domain.name
                    << "' is kept with another type than it is declared with"
                    << std::endl;
        return false;
      }
      continue;
    }
    ownStorage[i] = variable(arg.type, llvm::Constant::getNullValue(arg.type),
                             prefix + "_" + arg.name);
  }
  auto storage = [&](llvm::IRBuilder<> &builder, size_t i) -> llvm::Value * {
    if (ownStorage[i]) {
      return ownStorage[i];
    }
    return builder.CreateStructGEP(
        info->structType, stateBlock,
        info->varIndices.at(domain.arguments[i].name));
  };

  auto callDomain = [&](llvm::IRBuilder<> &builder,
                        const std::string &suffix) -> llvm::Value * {
    auto *target = definedFunction(domain.name + suffix, state);
    std::vector<llvm::Value *> args;
    const size_t offset = target->arg_size() > argumentCount ? 1 : 0;
    if (offset) {
      args.push_back(stateBlock);
    }
    for (size_t i = 0; i < argumentCount; ++i) {
      args.push_back(storage(builder, i));
    }
    // _load takes nothing
    args.resize(target->arg_size());
    llvm::Value *result = builder.CreateCall(target, args);
    if (!result->getType()->isIntegerTy()) {
      result = llvm::ConstantInt::get(i32, 0);
    }
    result = builder.CreateZExtOrTrunc(result, i32);
    // The domain's status word, when it keeps one
    const std::string word = StrideCompiler::statusName(domain.name);
    if (info && info->varIndices.count(word)) {
      auto *field = builder.CreateStructGEP(info->structType, stateBlock,
                                            info->varIndices.at(word));
      result = builder.CreateOr(
          result, builder.CreateZExt(builder.CreateLoad(i8, field), i32));
    }
    return result;
  };

  auto define = [&](const std::string &suffix, size_t parameters) {
    std::vector<llvm::Type *> types(parameters, ptr);
    auto *function = llvm::Function::Create(
        llvm::FunctionType::get(i32, types, false),
        llvm::GlobalValue::ExternalLinkage, hostSymbol(domain, suffix), module);
    llvm::BasicBlock::Create(ctx, "entry", function);
    return function;
  };
  // Returns code when condition holds, and goes on otherwise
  auto returnIf = [&](llvm::IRBuilder<> &builder, llvm::Value *condition,
                      int code) {
    auto *function = builder.GetInsertBlock()->getParent();
    auto *stop = llvm::BasicBlock::Create(ctx, "stop", function);
    auto *next = llvm::BasicBlock::Create(ctx, "next", function);
    builder.CreateCondBr(condition, stop, next);
    builder.SetInsertPoint(stop);
    builder.CreateRet(llvm::ConstantInt::get(i32, code));
    builder.SetInsertPoint(next);
  };
  auto notInitialized = [&](llvm::IRBuilder<> &builder) {
    return builder.CreateICmpEQ(builder.CreateLoad(i8, initialized),
                                llvm::ConstantInt::get(i8, 0));
  };

  if (domain.hasLoad) {
    llvm::IRBuilder<> builder(&define(kLoad, 0)->getEntryBlock());
    auto *target = definedFunction(domain.name + kLoad, state);
    if (target->arg_empty()) {
      builder.CreateCall(target);
    }
    builder.CreateRet(llvm::ConstantInt::get(i32, 0));
  }
  {
    // Every start is the same: _init leaves the memory of the modules the
    // domain uses alone, so the whole block goes back to its default first
    llvm::IRBuilder<> builder(&define(kInit, 0)->getEntryBlock());
    if (stateBlock) {
      const auto align = layout.getABITypeAlign(info->structType);
      const uint64_t size =
          layout.getTypeAllocSize(info->structType);
      if (stateDefault) {
        builder.CreateMemCpy(stateBlock, align, stateDefault, align, size);
      } else {
        builder.CreateMemSet(stateBlock, llvm::ConstantInt::get(i8, 0), size,
                             align);
      }
    }
    auto *result = callDomain(builder, kInit);
    builder.CreateStore(llvm::ConstantInt::get(i8, 1), initialized);
    builder.CreateRet(result);
  }
  if (domain.hasReset) {
    llvm::IRBuilder<> builder(&define(kReset, 0)->getEntryBlock());
    returnIf(builder, notInitialized(builder), kHostNotInitialized);
    builder.CreateRet(callDomain(builder, kReset));
  }
  {
    auto *function = define(kProcess, argumentCount);
    llvm::IRBuilder<> builder(&function->getEntryBlock());
    returnIf(builder, notInitialized(builder), kHostNotInitialized);
    llvm::Value *anyNull = nullptr;
    for (size_t i = 0; i < argumentCount; ++i) {
      function->getArg(i)->setName(domain.arguments[i].name);
      auto *isNull = builder.CreateIsNull(function->getArg(i));
      anyNull = anyNull ? builder.CreateOr(anyNull, isNull) : isNull;
    }
    if (anyNull) {
      returnIf(builder, anyNull, kHostNullArgument);
    }
    for (size_t i = 0; i < argumentCount; ++i) {
      const auto &arg = domain.arguments[i];
      if (arg.isOutput) {
        continue;
      }
      if (arg.type->isIntegerTy(1)) {
        // A C bool is a byte
        auto *byte = builder.CreateLoad(i8, function->getArg(i));
        builder.CreateStore(
            builder.CreateICmpNE(byte, llvm::ConstantInt::get(i8, 0)),
            storage(builder, i));
      } else {
        copyValue(builder, layout, arg.type, storage(builder, i),
                  function->getArg(i));
      }
    }
    auto *result = callDomain(builder, kProcess);
    for (size_t i = 0; i < argumentCount; ++i) {
      const auto &arg = domain.arguments[i];
      if (arg.isOutput) {
        copyValue(builder, layout, arg.type, function->getArg(i),
                  storage(builder, i));
      }
    }
    builder.CreateRet(result);
  }
  return true;
}

std::string
HostInterface::headerSupport(const std::vector<HostDomain> &domains) {
  std::set<std::string> used;
  for (const auto &domain : domains) {
    for (const auto &arg : domain.arguments) {
      used.insert(arg.cType);
    }
  }
  std::ostringstream ss;
  ss << R"(/* Checks made when a file that includes this header is compiled */
#ifndef STRIDE_CHECK
#if defined(__cplusplus) && (__cplusplus >= 201103L || defined(_MSC_VER))
#define STRIDE_CHECK(condition, name, message) static_assert(condition, message)
#elif !defined(__cplusplus) && defined(__STDC_VERSION__) && \
    __STDC_VERSION__ >= 201112L
#define STRIDE_CHECK(condition, name, message) _Static_assert(condition, message)
#else /* the error names the array, which says what is wrong */
#define STRIDE_CHECK(condition, name, message) \
  extern char name[(condition) ? 1 : -1]
#endif
#endif

)";
  auto sizeCheck = [&](const std::string &type, int size) {
    if (!used.count(type)) {
      return;
    }
    ss << "STRIDE_CHECK(sizeof(" << type << ") == " << size
       << ", stride_error_" << type << "_is_not_" << size << "_bytes_here,\n"
       << "             \"Stride: the compiled program uses a " << size
       << "-byte " << type << ", but this compiler's " << type
       << " has another size. Compile the Stride program for this target "
          "(--target), or change the compiler's "
       << type << " size.\");\n";
  };
  sizeCheck("double", 8);
  sizeCheck("float", 4);
  sizeCheck("bool", 1);
  ss << R"(
/* What the functions below return: 0 when all went well, one of these when
 * the call did nothing, or else the domain's status (<Domain>.status), which
 * stays set until the Stride program clears it. */
#ifndef STRIDE_HOST_STATUS_DEFINED
#define STRIDE_HOST_STATUS_DEFINED
#define STRIDE_HOST_NOT_INITIALIZED )"
     << kHostNotInitialized << R"( /* <Domain>_init was not called */
#define STRIDE_HOST_NULL_ARGUMENT )"
     << kHostNullArgument << R"( /* an argument is NULL */
/* The first problem in a status, as text */
static inline const char *stride_host_status_message(int32_t status) {
  if (status & STRIDE_HOST_NOT_INITIALIZED)
    return "the domain is not initialized: call its _init function first";
  if (status & STRIDE_HOST_NULL_ARGUMENT)
    return "an argument is NULL: every input and output needs a variable";
  if (status & 1)
    return "a result did not fit and was cut off";
  if (status & 2)
    return "an input could not be used";
  if (status & 4)
    return "a value or index was out of range";
  if (status & 8)
    return "a resource was not available";
  if (status & 16)
    return "an operation did not finish in time";
  if (status & 32)
    return "a hardware communication error";
  if (status & 64)
    return "a loop stopped at its iteration limit";
  if (status & 128)
    return "a platform error";
  return "no error";
}
#endif

)";
  return ss.str();
}

std::string HostInterface::headerDomain(const HostDomain &domain) {
  std::ostringstream ss;
  if (!domain.unavailable.empty()) {
    ss << "/* Domain " << domain.name << " cannot be called from C: "
       << domain.unavailable << ". */\n\n";
    return ss.str();
  }
  if (!domain.hasInit || !domain.hasProcess) {
    return "";
  }
  std::string parameters;
  std::string names;
  for (const auto &arg : domain.arguments) {
    if (!parameters.empty()) {
      parameters += ", ";
      names += ", ";
    }
    parameters += (arg.isOutput ? "" : "const ") + arg.cType + "* " + arg.name;
    names += arg.name;
  }
  if (parameters.empty()) {
    parameters = "void";
  }

  ss << "/* Domain " << domain.name << ". The object holds its state: there is "
     << "one instance, to be\n * used from one thread at a time.\n"
     << " * If the linker cannot find a \"..." << "stride_header_must_match_"
     << "object...\" symbol, this\n * header and the object come from different "
     << "versions of the Stride program:\n * generate both again. */\n";
  auto function = [&](const std::string &suffix, const std::string &params,
                      const std::string &args, const std::string &comment) {
    const std::string symbol = hostSymbol(domain, suffix);
    ss << "extern int32_t " << symbol << "(" << params << ");\n";
    ss << "/**\n" << comment << " */\n";
    ss << "static inline int32_t " << domain.name << suffix << "(" << params
       << ") {\n  return " << symbol << "(" << args << ");\n}\n\n";
  };
  if (domain.hasLoad) {
    function(kLoad, "void", "",
             " * @brief Runs the onLoad streams of " + domain.name +
                 " once per program. " + domain.name + "_init calls it\n"
                 " * first; call it earlier to load before that.\n");
  }
  function(kInit, "void", "",
           " * @brief Starts " + domain.name +
               " from its defaults. Call it before the functions below.\n");
  if (domain.hasReset) {
    function(kReset, "void", "",
             " * @brief Resets the " + domain.name +
                 " domain state and runs onReset streams.\n");
  }
  std::string comment =
      " * @brief Executes one step of the " + domain.name + " domain.\n";
  for (const auto &arg : domain.arguments) {
    comment += std::string(" * @param[") + (arg.isOutput ? "out" : "in") +
               "] " + arg.name;
    if (arg.isArray) {
      comment += " an array of " + std::to_string(arg.elements);
    }
    comment += "\n";
  }
  function(kProcess, parameters, names, comment);
  return ss.str();
}

} // namespace strd
