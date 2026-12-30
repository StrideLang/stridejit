#include "stride/utils/logger.h"
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <limits>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_set>

// stride
#include "stride/parser/streamnode.h"
#include "stride/stridegen/codeanalysis.hpp"
#include "stride/stridegen/coderesolver.hpp"
#include "stride/stridegen/codevalidator.hpp"
#include "stride/utils/featureresolver.h"
#include "stride/stridegen/stridesystem.hpp"
#include "stride/utils/astfunctions.h"
#include "stride/utils/astquery.h"

// stridejit
#include "stride/stridejit/bufferspec.hpp"
#include "stride/stridejit/clockstart.hpp"
#include "stride/stridejit/statemachine.hpp"
#include "stride/stridejit/strideenvironment.hpp"
#include "stride/stridejit/stridegenerator.hpp"
#include "stride/stridejit/strideruntime_random.h"
#include "stride/stridejit/strideruntime_gpio.h"
#include "stride/stridejit/strideruntime_sleep.h"
#include "stride/stridejit/strideruntime_string.h"

// llvm
#include "llvm/ADT/StringRef.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/ExecutionEngine/JITEventListener.h"
#include "llvm/ExecutionEngine/JITSymbol.h"
#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/ExecutionUtils.h"
#include "llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h"
#include "llvm/ExecutionEngine/Orc/RTDyldObjectLinkingLayer.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"

#if LLVM_VERSION_MAJOR >= 17
#include "llvm/Analysis/CGSCCPassManager.h"
// #include "llvm/Analysis/CGSCCAnalysisManager.h"
#include "llvm/Analysis/LoopAnalysisManager.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Passes/OptimizationLevel.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/TargetSelect.h"

#else
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Scalar.h"
#include "llvm/Transforms/Scalar/GVN.h"
#endif

// JIT
#include "llvm/ExecutionEngine/Orc/LLJIT.h"
// #include "llvm/ExecutionEngine/Orc/ObjectTransformLayer.h"
#include "llvm/ExecutionEngine/Orc/ThreadSafeModule.h"

#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#if __has_include(<llvm/TargetParser/Host.h>)
#include "llvm/TargetParser/Host.h"
#else
#include "llvm/Support/Host.h"
#endif

using namespace strd;

StrideEnvironment::StrideEnvironment(std::string strideRoot)
    : m_strideRoot(strideRoot) {
  if (m_strideRoot.size() == 0) {
    m_strideRoot = ASTFunctions::getDefaultStrideRoot();
  }
  LOG_DEBUG() << "Using STRIDEROOT = " << m_strideRoot << std::endl;
}

void StrideEnvironment::initializeJIT() {
  if (!m_targetTriple.empty()) {
    llvm::InitializeAllTargetInfos();
    llvm::InitializeAllTargets();
    llvm::InitializeAllTargetMCs();
    llvm::InitializeAllAsmParsers();
    llvm::InitializeAllAsmPrinters();

    // Normalized: a 3-part triple such as thumbv7em-none-eabihf would
    // otherwise parse "eabihf" as the OS, leaving the environment unknown,
    // so the target silently got the soft-float calling convention.
    llvm::Triple theTriple(llvm::Triple::normalize(m_targetTriple));
    std::string error;
#if LLVM_VERSION_MAJOR >= 20
    const llvm::Target *target =
        llvm::TargetRegistry::lookupTarget(theTriple, error);
#else
    const llvm::Target *target =
        llvm::TargetRegistry::lookupTarget(theTriple.str(), error);
#endif
    if (target) {
      std::string targetCPU = m_targetCPU.empty() ? "generic" : m_targetCPU;
      if (targetCPU == "x86_64") {
        targetCPU = "x86-64";
      }
      llvm::TargetOptions opt;
  opt.FunctionSections = true;
  opt.DataSections = true;
  if (theTriple.getEnvironment() == llvm::Triple::EABIHF) {
    opt.FloatABIType = llvm::FloatABI::Hard;
  }
#if LLVM_VERSION_MAJOR >= 20
      auto TM = target->createTargetMachine(theTriple, targetCPU,
                                            m_targetFeatures, opt, std::nullopt);
#elif LLVM_VERSION_MAJOR >= 16
      auto TM = target->createTargetMachine(theTriple.str(), targetCPU,
                                            m_targetFeatures, opt, std::nullopt);
#else
      auto TM = target->createTargetMachine(theTriple.str(), targetCPU,
                                            m_targetFeatures, opt,
                                            llvm::Optional<llvm::Reloc::Model>());
#endif
      if (TM) {
        m_dataLayout = TM->createDataLayout();
        if (mStrideEnv.TheModule) {
          mStrideEnv.TheModule->setDataLayout(*m_dataLayout);
#if LLVM_VERSION_MAJOR >= 20
          mStrideEnv.TheModule->setTargetTriple(TM->getTargetTriple());
#else
          mStrideEnv.TheModule->setTargetTriple(TM->getTargetTriple().str());
#endif
        }
        return;
      }
    }
  }

  llvm::InitializeNativeTarget();
  llvm::InitializeNativeTargetAsmPrinter();
  if (auto JTMB = llvm::orc::JITTargetMachineBuilder::detectHost()) {
    if (auto TM = JTMB->createTargetMachine()) {
      m_dataLayout = (*TM)->createDataLayout();
      if (mStrideEnv.TheModule) {
        mStrideEnv.TheModule->setDataLayout(*m_dataLayout);
#if LLVM_VERSION_MAJOR >= 20
        mStrideEnv.TheModule->setTargetTriple((*TM)->getTargetTriple());
#else
        mStrideEnv.TheModule->setTargetTriple((*TM)->getTargetTriple().str());
#endif
      }
    }
  }
}

// A transition's trigger is the switch whose rising edge fires it
static bool validateTransitionTrigger(std::shared_ptr<DeclarationNode> decl,
                                      ASTNode tree) {
  auto trigger = decl->getPropertyValue("trigger");
  if (!trigger || trigger->getNodeType() == AST::None) {
    return true;
  }
  std::string where = decl->getFilename() + ":" +
                      std::to_string(decl->getLine()) + " transition '" +
                      decl->getName() + "'";
  if (trigger->getNodeType() != AST::Entity) {
    LOG_ERROR() << where << ": trigger must be the name of a switch, got "
                << trigger->toText() << std::endl;
    return false;
  }
  auto name = ASTQuery::getNodeName(trigger);
  auto switchDecl = ASTQuery::findDeclarationByName(name, {}, tree);
  if (!switchDecl) {
    LOG_ERROR() << where << ": trigger '" << name << "' is not declared"
                << std::endl;
    return false;
  }
  if (switchDecl->getNodeType() == AST::ArrayDeclaration ||
      (switchDecl->getEntityType() != "switch" &&
       switchDecl->getEntityType() != "trigger")) {
    LOG_ERROR() << where << ": trigger '" << name
                << "' must be a single switch, but it is "
                << (switchDecl->getNodeType() == AST::ArrayDeclaration
                        ? "a bundle of "
                        : "a ")
                << switchDecl->getEntityType() << std::endl;
    return false;
  }
  return true;
}

// Typed declarations (e.g. signal) only accept members of their typeClass.
// Switch and string data are declared with switch and string, not signal.
static bool validateDataTypes(std::shared_ptr<DeclarationNode> decl,
                              ASTNode tree, std::set<const void *> &visited) {
  if (visited.count(decl.get()) > 0) {
    return true;
  }
  visited.insert(decl.get());
  bool valid = true;
  // Transitions and the types that inherit _TransitionType
  if (ASTQuery::isTransitionNode(decl, {}, tree)) {
    valid &= validateTransitionTrigger(decl, tree);
  }
  auto unresolvedType = decl->getCompilerProperty("unresolvedType");
  if (unresolvedType && unresolvedType->getNodeType() == AST::String) {
    LOG_ERROR() << decl->getFilename() << ":" << decl->getLine()
                << " Can't resolve the data type of '" << decl->getName()
                << "'. The output type of '"
                << std::static_pointer_cast<ValueNode>(unresolvedType)
                       ->getStringValue()
                << "' comes from its output port. Declare '"
                << decl->getName() << "' with a type" << std::endl;
    valid = false;
  }
  auto typeNode = decl->getPropertyValue("type");
  if (typeNode && typeNode->getNodeType() == AST::Entity) {
    auto typeName = ASTQuery::getNodeName(typeNode);
    for (const auto &className : ASTQuery::getDataTypeClassNames(decl, tree)) {
      auto typeClass = ASTQuery::findTypeClass(className, tree);
      if (typeClass && !ASTQuery::isTypeClassMember(typeClass, typeName)) {
        LOG_ERROR() << decl->getFilename() << ":" << decl->getLine() << " "
                    << decl->getEntityType() << " '" << decl->getName()
                    << "' can't have type " << typeName << " (not in "
                    << className << ")" << std::endl;
        valid = false;
      }
    }
  }
  for (const auto &property : decl->getProperties()) {
    auto value = property->getValue();
    if (!value) {
      continue;
    }
    std::vector<ASTNode> children;
    if (value->getNodeType() == AST::List) {
      children = value->getChildren();
    } else {
      children.push_back(value);
    }
    for (const auto &child : children) {
      if (child->getNodeType() == AST::Declaration ||
          child->getNodeType() == AST::ArrayDeclaration) {
        valid &= validateDataTypes(
            std::static_pointer_cast<DeclarationNode>(child), tree, visited);
      }
    }
  }
  return valid;
}

// Buffer members follow the `buffer` schema type: only public properties
// may be read. (Read-only properties can't be declared; BufferSpec checks
// that.)
static bool validateBufferAccess(ASTNode node, ASTNode tree) {
  bool valid = true;
  if (node->getNodeType() == AST::MemberAccess) {
    auto access = std::static_pointer_cast<MemberAccessNode>(node);
    auto decl = ASTQuery::findDeclarationByName(access->getEntity(), {}, tree);
    if (decl && decl->getEntityType() == "buffer") {
      const auto &property = access->getPropertyName();
      auto schema = BufferSpec::propertyAccess(property, tree);
      std::string where = node->getFilename() + ":" +
                          std::to_string(node->getLine()) + " buffer '" +
                          access->getEntity() + "'";
      if (!schema.declared || !schema.isPublic) {
        std::string publicList;
        for (const auto &name : BufferSpec::publicProperties(tree)) {
          publicList += (publicList.empty() ? "" : ", ") + name;
        }
        LOG_ERROR() << where << " has no public property '" << property
                    << "'. Public properties: " << publicList << std::endl;
        valid = false;
      } else if (!BufferSpec::fromDeclaration(decl, tree)
                      .isReadableByJit(property)) {
        LOG_ERROR() << where << ": reading '" << property
                    << "' is not supported by the JIT yet" << std::endl;
        valid = false;
      }
    }
  }
  if (node->getNodeType() == AST::Stream) {
    std::vector<ASTNode> members;
    ASTNode current = node;
    while (current && current->getNodeType() == AST::Stream) {
      auto stream = std::static_pointer_cast<StreamNode>(current);
      members.push_back(stream->getLeft());
      current = stream->getRight();
    }
    members.push_back(current);
    auto bufferNamed = [&](const std::string &name) {
      auto decl = ASTQuery::findDeclarationByName(name, {}, tree);
      return decl && decl->getEntityType() == "buffer" ? decl : nullptr;
    };
    for (size_t i = 0; i + 1 < members.size(); i++) {
      const auto &member = members[i];
      if (!member) {
        continue;
      }
      std::string where = member->getFilename() + ":" +
                          std::to_string(member->getLine()) + " ";
      // A buffer named on its own is only a push target
      if (member->getNodeType() == AST::Entity &&
          bufferNamed(ASTQuery::getNodeName(member))) {
        LOG_ERROR() << where << "buffer '" << ASTQuery::getNodeName(member)
                    << "' can't be read directly. Read '"
                    << ASTQuery::getNodeName(member)
                    << ".frame' to peek at the current frame" << std::endl;
        valid = false;
      }
      // `Buf.frame >> Block` copies frameSize elements
      if (member->getNodeType() == AST::MemberAccess) {
        auto access = std::static_pointer_cast<MemberAccessNode>(member);
        auto bufferDecl = bufferNamed(access->getEntity());
        const auto &next = members[i + 1];
        if (bufferDecl && access->getPropertyName() == "frame" && next &&
            next->getNodeType() == AST::Entity) {
          auto blockDecl = ASTQuery::findDeclarationForNode(next, {}, tree);
          if (blockDecl && blockDecl->getNodeType() == AST::ArrayDeclaration) {
            std::vector<LangError> errors;
            int blockSize =
                ASTQuery::getEntityDeclaredSize(blockDecl, {}, tree, &errors);
            auto spec = BufferSpec::fromDeclaration(bufferDecl, tree);
            if (spec.valid() && blockSize != spec.frameSize) {
              LOG_ERROR() << where << "'" << blockDecl->getName() << "' has "
                          << blockSize << " elements but the frame of buffer '"
                          << spec.name << "' has " << spec.frameSize
                          << std::endl;
              valid = false;
            }
          }
        }
      }
    }
  }
  for (const auto &child : node->getChildren()) {
    if (child) {
      valid &= validateBufferAccess(child, tree);
    }
  }
  return valid;
}

static bool validateDataTypes(ASTNode tree) {
  std::set<const void *> visited;
  bool valid = true;
  for (const auto &child : tree->getChildren()) {
    if (child->getNodeType() == AST::Declaration ||
        child->getNodeType() == AST::ArrayDeclaration) {
      auto decl = std::static_pointer_cast<DeclarationNode>(child);
      valid &= validateDataTypes(decl, tree, visited);
      if (decl->getEntityType() == "buffer") {
        auto spec = BufferSpec::fromDeclaration(decl, tree);
        for (const auto &error : spec.errors) {
          LOG_ERROR() << error << std::endl;
        }
        valid &= spec.valid();
      }
    } else if (child->getNodeType() == AST::Stream) {
      valid &= validateBufferAccess(child, tree);
    }
  }
  return valid;
}

namespace {
void lowerCompileChecks(ASTNode root);

// Absolute and lexically normal, lowercased on Windows
std::string normalizedPath(const std::string &path) {
  std::error_code ec;
  std::string text =
      std::filesystem::absolute(path, ec).lexically_normal().generic_string();
#ifdef _WIN32
  std::transform(text.begin(), text.end(), text.begin(), [](char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  });
#endif
  return text;
}

// Whether file is inside dir, compared as normalizedPath()s
bool isInsideDirectory(const std::string &file, const std::string &dir) {
  if (file.empty() || dir.empty()) {
    return false;
  }
  std::string root = normalizedPath(dir);
  if (!root.empty() && root.back() != '/') {
    root += '/';
  }
  return normalizedPath(file).rfind(root, 0) == 0;
}

// Whether the file declares a hardware layer (core, device or hardwareBoard).
// HardwareResolver::checkHardware checks those files against the hardware
// schema, with their own imports, which the validator doesn't see. Imports
// copy only the declarations the program uses, so the file is read again.
bool isHardwareLayerFile(const std::string &file) {
  auto tree = AST::parseFile(file.c_str(), nullptr);
  if (!tree) {
    return false;
  }
  for (const auto &node : tree->getChildren()) {
    if (node && node->getNodeType() == AST::Declaration) {
      const auto &type =
          std::static_pointer_cast<DeclarationNode>(node)->getEntityType();
      if (type == "core" || type == "device" || type == "hardwareBoard") {
        return true;
      }
    }
  }
  return false;
}
} // namespace

bool StrideEnvironment::prepareTree(ASTNode tree) {
  if (!tree) {
    return false;
  }
  if (tree->getCompilerProperty("isPrepared")) {
    return true;
  }
  tree->setCompilerProperty("isPrepared",
                            std::make_shared<ValueNode>(true, "", 0));

  FeatureConfig featConfig{m_enabledFeatures, m_disabledFeatures,
                           m_exclusiveChoices, m_useDefaultFeatures};
  FeatureResolver featResolver(tree, featConfig);
  if (!featResolver.process()) {
    for (auto err : featResolver.getErrors()) {
      LOG_ERROR() << err.getErrorText() << std::endl;
    }
    return false;
  }

  auto systemNodes = ASTQuery::getSystemNodes(tree);
  if (systemNodes.size() == 0) {
    auto systemNode = std::make_shared<SystemNode>(
        !m_systemOverride.empty() ? m_systemOverride : "Desktop", 1, 0, __FILE__,
        __LINE__);
    tree->addChild(systemNode);
    systemNodes.push_back(systemNode);
  } else if (!m_systemOverride.empty()) {
    systemNodes.front()->setPlatformName(m_systemOverride);
  }
  if (!m_boardOverride.empty() && !systemNodes.empty()) {
    systemNodes.front()->setHwPlatforms({m_boardOverride});
  }

  // Before resolving, so the streams it adds are resolved like any other
  lowerCompileChecks(tree);

  const std::string strideRoot = !m_strideRoot.empty()
                                     ? m_strideRoot
                                     : ASTFunctions::getDefaultStrideRoot();
  ComponentDiscoveryOptions compOpts = m_componentOpts;
  if (compOpts.strideRoot.empty()) {
    compOpts.strideRoot = strideRoot;
  }
  CodeResolver resolver(tree, strideRoot, SystemConfiguration(),
                        featResolver.resolvedConfig(), compOpts,
                        m_includePaths);
  resolver.process();
  // Errors the resolver can't compile past, such as a gpioPin the board
  // can't support. Its warnings, such as a framework's support level, don't
  // stop the build (unless --deny-warnings is active).
  bool resolved = true;
  for (const auto &error : resolver.getErrors()) {
    if (error.severity == LangError::Error || m_denyWarnings) {
      LOG_ERROR() << error.getErrorText() << std::endl;
      resolved = false;
    } else {
      LOG_WARNING() << error.getErrorText() << std::endl;
    }
  }

  // Record active components, validate systemDependencies opt-in, and collect
  // declared @symbol allowlists for native JIT components.
  if (auto sys = resolver.getSystem()) {
    for (const auto &comp : sys->activeComponents()) {
      bool exists = false;
      for (const auto &existing : m_activeComponents) {
        if (existing.name == comp.name && existing.version == comp.version) {
          exists = true;
          break;
        }
      }
      if (!exists) {
        m_activeComponents.push_back(comp);
      }
      for (const auto &sysDep : comp.systemDependencies) {
        bool allowed =
            m_allowSystemLibs ||
            std::find(m_allowedSystemLibs.begin(), m_allowedSystemLibs.end(),
                      sysDep) != m_allowedSystemLibs.end();
        if (!allowed) {
          LOG_ERROR() << "Component '" << comp.name
                      << "' requires system library '" << sysDep
                      << "'; pass --allow-system-libs or --allow-system-lib="
                      << sysDep << std::endl;
          resolved = false;
        }
      }
    }
  }
  if (tree) {
    for (const auto &child : tree->getChildren()) {
      if (!child || child->getNodeType() != AST::Declaration) {
        continue;
      }
      auto decl = std::static_pointer_cast<DeclarationNode>(child);
      if (decl->getEntityType() != "platformModule" &&
          decl->getEntityType() != "platformEntity") {
        continue;
      }
      auto compNameProp = decl->getCompilerProperty("_component_name");
      if (!compNameProp || compNameProp->getNodeType() != AST::String) {
        continue;
      }
      std::string compName =
          std::static_pointer_cast<ValueNode>(compNameProp)->getStringValue();
      std::string proc = ASTQuery::stringProperty(decl, "processing");
      if (!proc.empty() && proc[0] == '@') {
        auto &syms = m_componentSymbols[compName];
        if (std::find(syms.begin(), syms.end(), proc) == syms.end()) {
          syms.push_back(proc);
        }
      }
    }
  }
  if (resolved && m_validate) {
    // The tree holds the library and framework declarations the program
    // uses, which the validator walks too. What is wrong in strideroot is
    // reported when the program is itself in strideroot (the library's own
    // tests), not to every program that uses it. Hardware layer files are
    // checked against their schema instead.
    CodeValidator validator(tree);
    const bool programInRoot =
        !tree->getFilename().empty() &&
        isInsideDirectory(tree->getFilename(), strideRoot);
    std::map<std::string, bool> skippedFiles;
    auto skip = [&](const LangError &diagnostic) {
      auto skipped = skippedFiles.find(diagnostic.filename);
      if (skipped == skippedFiles.end()) {
        skipped =
            skippedFiles
                .emplace(diagnostic.filename,
                         (!programInRoot &&
                          isInsideDirectory(diagnostic.filename, strideRoot)) ||
                             isHardwareLayerFile(diagnostic.filename))
                .first;
      }
      return skipped->second;
    };
    for (const auto &error : validator.getErrors()) {
      if (!skip(error)) {
        LOG_ERROR() << error.getErrorText() << std::endl;
        resolved = false;
      }
    }
    // Library code takes its domain from a port: naming a domain is for
    // frameworks and programs. Checked with the library's own tests.
    if (programInRoot) {
      const std::string libraryDir = strideRoot + "/library";
      std::function<void(const ASTNode &)> checkNamedDomains =
          [&](const ASTNode &node) {
            if (!node || (node->getNodeType() != AST::Declaration &&
                          node->getNodeType() != AST::ArrayDeclaration)) {
              return;
            }
            auto decl = std::static_pointer_cast<DeclarationNode>(node);
            const std::string file = decl->getFilename();
            std::string normalized = file;
            std::replace(normalized.begin(), normalized.end(), '\\', '/');
            const bool inLibrary =
                isInsideDirectory(file, libraryDir) &&
                normalized.find("/tests/") == std::string::npos;
            auto domain = decl->getPropertyValue("domain");
            // Written in the library file, not filled in by the compiler
            // from a call site (whose location is the caller's)
            const bool writtenHere =
                domain && domain->getFilename() == decl->getFilename();
            if (inLibrary && writtenHere &&
                domain->getNodeType() == AST::Entity &&
                decl->getEntityType() != "_domainDefinition") {
              const std::string name = ASTQuery::getNodeName(domain);
              if (ASTQuery::findDomainDeclaration(name, tree)) {
                LangError error;
                error.type = LangError::NamedDomainInLibrary;
                domain->copyLocationTo(error);
                error.errorTokens = {decl->getName(), name};
                LOG_ERROR() << error.getErrorText() << std::endl;
                resolved = false;
              }
            }
            for (const auto &property : decl->getProperties()) {
              auto value = property ? property->getValue() : nullptr;
              if (value && value->getNodeType() == AST::List) {
                for (const auto &child : value->getChildren()) {
                  checkNamedDomains(child);
                }
              }
            }
          };
      for (const auto &child : tree->getChildren()) {
        checkNamedDomains(child);
      }
    }
    // Lossy conversions are shown by --report-conversions
    for (const auto &warning : validator.getWarnings()) {
      if (warning.type != LangError::LossyConversion && !skip(warning)) {
        LOG_WARNING() << warning.getErrorText() << std::endl;
      }
    }
  }
  return resolved;
}

namespace {

std::shared_ptr<DeclarationNode>
findFrameworkDescription(const std::vector<ASTNode> &members) {
  for (const auto &member : members) {
    if (member->getNodeType() == AST::Declaration) {
      auto decl = std::static_pointer_cast<DeclarationNode>(member);
      if (decl->getEntityType() == "_frameworkDescription") {
        return decl;
      }
    }
  }
  return nullptr;
}

std::string stringProperty(const std::shared_ptr<DeclarationNode> &decl,
                           const std::string &name) {
  auto value = decl ? decl->getPropertyValue(name) : nullptr;
  if (value && value->getNodeType() == AST::String) {
    return std::static_pointer_cast<ValueNode>(value)->getStringValue();
  }
  return {};
}

bool isLlvmCodegen(const std::shared_ptr<DeclarationNode> &decl) {
  auto value = decl ? decl->getPropertyValue("codegen") : nullptr;
  if (!value) {
    return false;
  }
  if (value->getNodeType() == AST::Entity) {
    auto entity = std::static_pointer_cast<EntityNode>(value);
    const auto &ns = entity->getNamespaceList();
    return entity->getName() == "Llvm" &&
           (ns.empty() || (ns.size() == 1 && ns[0] == "Codegen"));
  }
  if (value->getNodeType() == AST::String) {
    return std::static_pointer_cast<ValueNode>(value)->getStringValue() ==
           "llvm";
  }
  return false;
}

} // namespace

std::vector<ASTNode> StrideEnvironment::hostPlatformMembers() const {
  return ASTFunctions::loadAllInDirectory(m_strideRoot +
                                          "/frameworks/Desktop/1.0/platformlib");
}

std::vector<ASTNode>
StrideEnvironment::frameworkPlatformMembers(const ASTNode &tree) const {
  auto systems = tree ? ASTQuery::getSystemNodes(tree)
                      : std::vector<std::shared_ptr<SystemNode>>{};
  if (systems.empty() || systems.front()->platformName() == "Desktop") {
    return hostPlatformMembers();
  }

  const auto &systemNode = systems.front();
  FeatureConfig featConfig{m_enabledFeatures, m_disabledFeatures,
                           m_exclusiveChoices, m_useDefaultFeatures};
  StrideSystem system(m_strideRoot, systemNode->platformName(),
                      systemNode->majorVersion(), systemNode->minorVersion(),
                      {}, featConfig);
  auto frameworks = system.getFrameworks();
  if (frameworks.empty()) {
    return hostPlatformMembers();
  }

  // Follow `inherits` while the frameworks generate LLVM IR. A platformModule
  // name declared by a framework hides every inherited overload of that name.
  auto moduleName = [](const ASTNode &member) -> std::string {
    if (member->getNodeType() != AST::Declaration &&
        member->getNodeType() != AST::ArrayDeclaration) {
      return {};
    }
    auto decl = std::static_pointer_cast<DeclarationNode>(member);
    return decl->getEntityType() == "platformModule" ? decl->getName()
                                                     : std::string();
  };
  std::vector<ASTNode> members;
  std::set<std::string> overridden;
  std::set<std::string> visited;
  std::string framework = frameworks.front()->getFramework();
  std::string version = frameworks.front()->getFrameworkVersion();
  while (!framework.empty() && visited.insert(framework).second) {
    auto loaded = ASTFunctions::loadAllInDirectory(
        m_strideRoot + "/frameworks/" + framework + "/" + version +
        "/platformlib");
    auto description = findFrameworkDescription(loaded);
    if (!isLlvmCodegen(description) && framework != "Desktop") {
      break; // a C++ template framework: nothing usable for LLVM
    }
    std::set<std::string> declaredHere;
    for (const auto &member : loaded) {
      auto name = moduleName(member);
      if (!name.empty() && overridden.count(name)) {
        continue;
      }
      if (!name.empty()) {
        declaredHere.insert(name);
      }
      members.push_back(member);
    }
    overridden.insert(declaredHere.begin(), declaredHere.end());
    framework = stringProperty(description, "inherits");
    version = stringProperty(description, "inheritsVersion");
  }
  return members.empty() ? hostPlatformMembers() : members;
}

void StrideEnvironment::declarePlatformModules(
    const std::vector<ASTNode> &members, std::vector<ASTNode> &frameworkScope,
    StrideCompiler &state) {
  for (const auto &member : members) {
    if (member->getNodeType() != AST::Declaration &&
        member->getNodeType() != AST::ArrayDeclaration) {
      continue;
    }
    auto decl = std::static_pointer_cast<DeclarationNode>(member);
    if (decl->getEntityType() == "platformModule" ||
        decl->getEntityType() == "platformEntity") {
      StrideGenerator::generatePlatformFunctionSignature(decl, frameworkScope,
                                                         state);
    }
  }
}

bool StrideEnvironment::generateAllRootFunctions(ASTNode root) {
  if (!root)
    return false;

  ScopeStack scope;
  scope.push_back({root, {}});

  for (const auto &child : root->getChildren()) {
    if (child->getNodeType() == AST::Declaration ||
        child->getNodeType() == AST::ArrayDeclaration) {
      auto decl = std::static_pointer_cast<DeclarationNode>(child);
      std::string entType = decl->getEntityType();

      bool isCallable = (entType == "module" || entType == "reaction" ||
                         entType == "function" || entType == "loop");
      if (!isCallable) {
        auto typeDecl = ASTQuery::findTypeDeclaration(decl, scope, root);
        if (typeDecl) {
          auto inherited = ASTQuery::getInheritedTypes(typeDecl, scope, root);
          for (const auto &p : inherited) {
            if (p && (p->getName() == "_Reaction" || p->getName() == "_Module" ||
                      p->getName() == "_Loop")) {
              isCallable = true;
              break;
            }
          }
        }
      }

      if (isCallable) {
        if (entType == "domain" || entType == "_domainDefinition" ||
            entType == "platformModule") {
          continue;
        }

        std::string funcName = ASTQuery::getNodeName(decl);
        if (mStrideEnv.FunctionProtos.find(funcName) ==
            mStrideEnv.FunctionProtos.end()) {
          StrideGenerator::generateStandaloneFunction(decl, root, scope,
                                                      mStrideEnv);
        }
      }
    }
  }
  return true;
}

bool StrideEnvironment::generateIr(std::string path, bool emitAllFunctions) {
  m_primarySourcePath = path;
  std::filesystem::path filePath(path);
  if (filePath.has_parent_path()) {
    std::string parentDir = filePath.parent_path().generic_string();
    if (std::find(m_includePaths.begin(), m_includePaths.end(), parentDir) ==
        m_includePaths.end()) {
      m_includePaths.insert(m_includePaths.begin(), parentDir);
    }
  }

  ASTNode tree = CacheManager::instance().loadCachedAST(
      filePath, {}, getPreparedAstCacheTag());
  if (!tree) {
    tree = AST::parseFile(path.c_str());
    if (!tree) {
      for (auto &error : AST::getParseErrors()) {
        LOG_ERROR() << error.getErrorText() << std::endl;
      }
      return false;
    }
    if (!prepareTree(tree)) {
      return false;
    }
  }
  return generateIr(tree, emitAllFunctions);
}

bool StrideEnvironment::generateIr(const std::vector<std::string> &paths,
                                   bool emitAllFunctions) {
  if (paths.empty()) {
    LOG_ERROR() << "No input files provided to generateIr." << std::endl;
    return false;
  }
  if (paths.size() == 1) {
    return generateIr(paths[0], emitAllFunctions);
  }

  for (const auto &p : paths) {
    std::filesystem::path filePath(p);
    if (filePath.has_parent_path()) {
      std::string parentDir = filePath.parent_path().generic_string();
      if (std::find(m_includePaths.begin(), m_includePaths.end(), parentDir) ==
          m_includePaths.end()) {
        m_includePaths.push_back(parentDir);
      }
    }
  }

  initializeJIT();

  for (const auto &p : paths) {
    ASTNode tree = CacheManager::instance().loadCachedAST(
        p, {}, getPreparedAstCacheTag());
    if (!tree) {
      tree = AST::parseFile(p.c_str());
      if (!tree) {
        for (auto &error : AST::getParseErrors()) {
          LOG_ERROR() << error.getErrorText() << std::endl;
        }
        return false;
      }
      if (!prepareTree(tree)) {
        return false;
      }
    }
    if (!validateDataTypes(tree)) {
      return false;
    }

    m_trees.push_back(tree);

    // Each file is compiled in its isolated scope into the shared LLVM Module
    ScopeStack globalScope;
    globalScope.push_back({nullptr, {}});
    // Signatures use the framework's types (Real may be Float32)
    mStrideEnv.registerDataTypes(tree);
    declarePlatformModules(frameworkPlatformMembers(tree),
                           globalScope.back().second, mStrideEnv);

    bool wasPreprocessed = tree->getCompilerProperty("preprocessed") != nullptr;
    if (!ASTFunctions::preprocess(tree, &globalScope)) {
      return false;
    }
    if (!wasPreprocessed && ASTQuery::getImportNodes(tree).empty()) {
      CacheManager::instance().saveCachedAST(p, tree, {},
                                             getPreparedAstCacheTag());
    }

    mStrideEnv.compileErrors = 0;
    StrideGenerator::compile(tree, globalScope, mStrideEnv);
    if (mStrideEnv.compileErrors > 0) {
      return false;
    }

    if (emitAllFunctions) {
      generateAllRootFunctions(tree);
    }
  }

  if (emitAllFunctions) {
    optimizeModule();
  } else {
    m_moduleOptimized = false;
  }
  return true;
}

bool StrideEnvironment::generateIr(ASTNode root, bool emitAllFunctions) {
  if (m_primarySourcePath.empty() && root && !root->getFilename().empty()) {
    m_primarySourcePath = root->getFilename();
  }

  if (m_debugInfo) {
    std::string relFile = root ? root->getRelativeFilename() : "";
    std::string absFile = root ? root->getAbsoluteFilename() : "";
    if (relFile.empty()) relFile = m_primarySourcePath;
    if (absFile.empty()) absFile = m_primarySourcePath;
    mStrideEnv.initializeDebugInfo(relFile, absFile);
  }

  if (!prepareTree(root)) {
    return false;
  }
  if (!validateDataTypes(root)) {
    return false;
  }

  ScopeStack globalScope;
  globalScope.push_back({nullptr, {}});
  // Signatures use the framework's types (Real may be Float32)
  mStrideEnv.registerDataTypes(root);
  declarePlatformModules(frameworkPlatformMembers(root),
                         globalScope.back().second, mStrideEnv);

  bool wasPreprocessed = root->getCompilerProperty("preprocessed") != nullptr;
  if (!ASTFunctions::preprocess(root, &globalScope)) {
    return false;
  }
  if (!wasPreprocessed && !root->getFilename().empty() &&
      ASTQuery::getImportNodes(root).empty()) {
    CacheManager::instance().saveCachedAST(root->getFilename(), root, {},
                                           getPreparedAstCacheTag());
  }
  m_trees.push_back(root);

  if (!evaluateConstantFills(root)) {
    return false;
  }

  initializeJIT();

  mStrideEnv.strictErrors = 0;
  mStrideEnv.compileErrors = 0;
  StrideGenerator::compile(root, globalScope, mStrideEnv);
  if (mStrideEnv.compileErrors > 0) {
    return false;
  }
  if (mStrideEnv.strict && mStrideEnv.strictErrors > 0) {
    LOG_ERROR() << mStrideEnv.strictErrors
                << " String write(s) can be cut off (strict)." << std::endl;
    return false;
  }

  if (emitAllFunctions) {
    generateAllRootFunctions(root);
    optimizeModule();
  } else {
    m_moduleOptimized = false;
  }
  return true;
}

namespace {
// A root constant declared without a value, which streams can fill
std::shared_ptr<DeclarationNode> unfilledConstant(const std::string &name,
                                                  ASTNode root) {
  for (const auto &child : root->getChildren()) {
    if (child->getNodeType() != AST::Declaration &&
        child->getNodeType() != AST::ArrayDeclaration) {
      continue;
    }
    auto decl = std::static_pointer_cast<DeclarationNode>(child);
    if (decl->getName() != name || decl->getEntityType() != "constant") {
      continue;
    }
    auto value = decl->getPropertyValue("value");
    if (!value || value->getNodeType() == AST::None) {
      return decl;
    }
  }
  return nullptr;
}

// The block a stream writes last: `... >> Table;`
ASTNode streamDestination(const std::shared_ptr<StreamNode> &stream) {
  ASTNode right = stream->getRight();
  while (right && right->getNodeType() == AST::Stream) {
    right = std::static_pointer_cast<StreamNode>(right)->getRight();
  }
  return right;
}

// The name of a root block the stream reads that is not a constant filled by
// then (a signal, a switch, an unfilled constant), or empty. written is the
// block the stream writes, which it does not read.
std::string runtimeRead(const ASTNode &node, ASTNode root,
                        const std::set<std::string> &filled,
                        const ASTNode &written = nullptr) {
  if (!node || node == written) {
    return std::string();
  }
  if (node->getNodeType() == AST::Entity ||
      node->getNodeType() == AST::Array) {
    const std::string name = ASTQuery::getNodeName(node);
    for (const auto &child : root->getChildren()) {
      if (child->getNodeType() != AST::Declaration &&
          child->getNodeType() != AST::ArrayDeclaration) {
        continue;
      }
      auto decl = std::static_pointer_cast<DeclarationNode>(child);
      if (decl->getName() != name) {
        continue;
      }
      const std::string type = decl->getEntityType();
      if (type == "signal" || type == "switch" || type == "trigger" ||
          type == "string" || type == "buffer") {
        return name;
      }
      if (type == "constant" && unfilledConstant(name, root) &&
          !filled.count(name)) {
        return name;
      }
    }
  }
  if (node->getNodeType() == AST::Function) {
    for (const auto &property :
         std::static_pointer_cast<FunctionNode>(node)->getProperties()) {
      auto read = runtimeRead(property->getValue(), root, filled, written);
      if (!read.empty()) {
        return read;
      }
    }
  }
  if (node->getNodeType() == AST::Stream) {
    auto stream = std::static_pointer_cast<StreamNode>(node);
    auto read = runtimeRead(stream->getLeft(), root, filled, written);
    if (read.empty()) {
      read = runtimeRead(stream->getRight(), root, filled, written);
    }
    return read;
  }
  for (const auto &child : node->getChildren()) {
    auto read = runtimeRead(child, root, filled, written);
    if (!read.empty()) {
      return read;
    }
  }
  return std::string();
}

// The first platform module the node calls, directly or through the modules,
// loops and reactions it calls, that calls into the host (an @function in
// its processing) without being declared `pure: on`; or empty. Such a module
// may read state that does not exist while compiling (the game), so it must
// not run then. Platform modules made only of LLVM instructions are pure by
// construction, and the framework's own library is part of the compiler.
std::string impureCall(const ASTNode &node, ASTNode root,
                       std::set<std::string> &visited,
                       const std::string &frameworksFolder) {
  if (!node) {
    return std::string();
  }
  if (node->getNodeType() == AST::Function) {
    auto function = std::static_pointer_cast<FunctionNode>(node);
    const std::string name = function->getName();
    if (visited.insert(name).second) {
      for (const auto &child : root->getChildren()) {
        if (child->getNodeType() != AST::Declaration) {
          continue;
        }
        auto decl = std::static_pointer_cast<DeclarationNode>(child);
        const std::string declName = decl->getName();
        // Overloads are named Name@Types
        if (declName != name && declName.rfind(name + "@", 0) != 0) {
          continue;
        }
        if (decl->getEntityType() == "platformModule") {
          std::string file = decl->getFilename();
          std::replace(file.begin(), file.end(), '\\', '/');
          if (!frameworksFolder.empty() &&
              file.rfind(frameworksFolder, 0) == 0) {
            continue; // The framework's library
          }
          auto processing = decl->getPropertyValue("processing");
          auto pure = decl->getPropertyValue("pure");
          const bool callsHost =
              processing && processing->getNodeType() == AST::String &&
              std::static_pointer_cast<ValueNode>(processing)
                      ->getStringValue()
                      .find('@') != std::string::npos;
          const bool declaredPure =
              pure && pure->getNodeType() == AST::Switch &&
              std::static_pointer_cast<ValueNode>(pure)->getSwitchValue();
          if (callsHost && !declaredPure) {
            return declName;
          }
        } else {
          for (const auto &property : decl->getProperties()) {
            auto called = impureCall(property->getValue(), root, visited,
                                     frameworksFolder);
            if (!called.empty()) {
              return called;
            }
          }
        }
      }
    }
    for (const auto &property : function->getProperties()) {
      auto called =
          impureCall(property->getValue(), root, visited, frameworksFolder);
      if (!called.empty()) {
        return called;
      }
    }
    return std::string();
  }
  if (node->getNodeType() == AST::Stream) {
    auto stream = std::static_pointer_cast<StreamNode>(node);
    auto called = impureCall(stream->getLeft(), root, visited,
                             frameworksFolder);
    return called.empty() ? impureCall(stream->getRight(), root, visited,
                                       frameworksFolder)
                          : called;
  }
  for (const auto &child : node->getChildren()) {
    auto called = impureCall(child, root, visited, frameworksFolder);
    if (!called.empty()) {
      return called;
    }
  }
  return std::string();
}

// Folds reads of the named constants with a known index, everywhere in node:
// Table[4] becomes the value, and Empty[Table[4]] becomes Empty[value].
// When validateBounds is true, sets outOfBoundsFound and logs an error if a
// folded constant index exceeds the target array's declared size.
void foldConstantReads(const ASTNode &node, ASTNode root,
                       const std::set<std::string> &names, bool validateBounds,
                       bool &outOfBoundsFound, bool isWriteTarget = false) {
  if (!node) {
    return;
  }
  auto fold = [&](const ASTNode &value, bool writeTarget) -> ASTNode {
    if (!value || value->getNodeType() != AST::Array) {
      return nullptr;
    }
    foldConstantReads(value, root, names, validateBounds, outOfBoundsFound,
                      false); // The index first (indices are always read)
    if (!writeTarget && names.count(ASTQuery::getNodeName(value))) {
      return ASTFunctions::resolveConstant(value, {}, root);
    }
    auto index = std::static_pointer_cast<ArrayNode>(value)->index();
    if (index && index->getChildren().size() == 1 &&
        index->getChildren()[0]->getNodeType() == AST::Int) {
      const int64_t idxVal =
          std::static_pointer_cast<ValueNode>(index->getChildren()[0])
              ->getIntValue();
      auto decl = ASTQuery::findDeclarationForNode(value, {}, root);
      if (idxVal < 0) {
        if (writeTarget) {
          if (validateBounds) {
            LOG_ERROR() << value->getFilename() << ":" << value->getLine()
                        << ": Array index " << idxVal
                        << " out of range for write to '"
                        << ASTQuery::getNodeName(value) << "'" << std::endl;
            outOfBoundsFound = true;
          }
          return nullptr;
        }
        // An index folded to a negative number reads nothing, as the resolver
        // reads a written negative index: off for a switch, 0 otherwise.
        // Neighbour tables hold -1 off the board, so Empty[Squares_SW[4]] at
        // the board's edge is off.
        const std::string dt =
            decl ? CodeAnalysis::getDataTypeForDeclaration(decl, {}, root)
                 : std::string();
        if (!decl || decl->getEntityType() == "switch" ||
            dt == DataTypes::Switch) {
          return std::make_shared<ValueNode>(
              false, value->getFilename().c_str(), value->getLine());
        }
        if (decl->getEntityType() == "string" || dt == DataTypes::String) {
          return std::make_shared<ValueNode>(
              std::string(""), value->getFilename().c_str(), value->getLine());
        }
        return std::make_shared<ValueNode>(
            static_cast<int64_t>(0), value->getFilename().c_str(),
            value->getLine());
      }
      if (validateBounds && decl &&
          decl->getNodeType() == AST::ArrayDeclaration) {
        std::vector<LangError> szErrors;
        int sz = ASTQuery::getEntityDeclaredSize(decl, {}, root, &szErrors);
        if (szErrors.empty() && sz >= 0 && idxVal >= sz) {
          LOG_ERROR() << value->getFilename() << ":" << value->getLine()
                      << ": Array index " << idxVal << " out of range for '"
                      << ASTQuery::getNodeName(value) << "' (size " << sz << ")"
                      << std::endl;
          outOfBoundsFound = true;
        }
      }
    }
    return nullptr;
  };
  switch (node->getNodeType()) {
  case AST::Stream: {
    auto stream = std::static_pointer_cast<StreamNode>(node);
    if (auto value = fold(stream->getLeft(), isWriteTarget)) {
      stream->setLeft(value);
    }
    foldConstantReads(stream->getLeft(), root, names, validateBounds,
                      outOfBoundsFound, isWriteTarget);
    if (stream->getRight() &&
        stream->getRight()->getNodeType() == AST::Array) {
      fold(stream->getRight(), true);
    } else {
      foldConstantReads(stream->getRight(), root, names, validateBounds,
                        outOfBoundsFound, true);
    }
    return;
  }
  case AST::Function:
    for (const auto &property :
         std::static_pointer_cast<FunctionNode>(node)->getProperties()) {
      if (auto value = fold(property->getValue(), false)) {
        property->replaceValue(value);
      }
      foldConstantReads(property->getValue(), root, names, validateBounds,
                        outOfBoundsFound, false);
    }
    return;
  case AST::Declaration:
  case AST::ArrayDeclaration:
    for (const auto &property :
         std::static_pointer_cast<DeclarationNode>(node)->getProperties()) {
      foldConstantReads(property->getValue(), root, names, validateBounds,
                        outOfBoundsFound, false);
    }
    return;
  case AST::List: {
    auto list = std::static_pointer_cast<ListNode>(node);
    const std::vector<ASTNode> members = list->getChildren();
    for (const auto &member : members) {
      if (auto value = fold(member, isWriteTarget)) {
        list->replaceMember(value, member);
      } else {
        foldConstantReads(member, root, names, validateBounds, outOfBoundsFound,
                          isWriteTarget);
      }
    }
    return;
  }
  case AST::Array:
    foldConstantReads(std::static_pointer_cast<ArrayNode>(node)->index(), root,
                      names, validateBounds, outOfBoundsFound, false);
    return;
  default:
    for (const auto &child : node->getChildren()) {
      foldConstantReads(child, root, names, validateBounds, outOfBoundsFound,
                        false);
    }
  }
}

// A filled constant's global in the evaluation's module, described before
// the module is handed to the JIT (which owns its types from then on)
struct FilledGlobal {
  enum class Kind { Switch, Integer, Float, Double, Other };
  std::string symbol;
  Kind kind{Kind::Other};
  size_t elementSize{0}; // Bytes
  uint64_t count{1};     // Elements, 1 for a scalar
  bool array{false};
};

FilledGlobal describeGlobal(llvm::GlobalVariable *global,
                            const llvm::DataLayout *layout) {
  FilledGlobal filled;
  filled.symbol = global->getName().str();
  llvm::Type *type = global->getValueType();
  if (type->isArrayTy()) {
    filled.array = true;
    filled.count = type->getArrayNumElements();
    type = type->getArrayElementType();
  }
  filled.elementSize = layout ? layout->getTypeAllocSize(type) : 0;
  if (type->isIntegerTy(1)) {
    filled.kind = FilledGlobal::Kind::Switch;
  } else if (type->isIntegerTy(8) || type->isIntegerTy(16) ||
             type->isIntegerTy(32) || type->isIntegerTy(64)) {
    filled.kind = FilledGlobal::Kind::Integer;
  } else if (type->isFloatTy()) {
    filled.kind = FilledGlobal::Kind::Float;
  } else if (type->isDoubleTy()) {
    filled.kind = FilledGlobal::Kind::Double;
  }
  return filled;
}

// Removes node from every list of the tree that holds it
void removeEverywhere(const ASTNode &tree, const ASTNode &node) {
  if (!tree) {
    return;
  }
  if (tree->getNodeType() == AST::Declaration ||
      tree->getNodeType() == AST::ArrayDeclaration) {
    for (const auto &property :
         std::static_pointer_cast<DeclarationNode>(tree)->getProperties()) {
      removeEverywhere(property->getValue(), node);
    }
    // A domain's streams grouped by rate, made by preprocessing
    removeEverywhere(tree->getCompilerProperty("streamStages"), node);
    return;
  }
  if (tree->getNodeType() != AST::List && tree->getNodeType() != AST::None) {
    return;
  }
  std::vector<ASTNode> children = tree->getChildren();
  const size_t count = children.size();
  children.erase(std::remove(children.begin(), children.end(), node),
                 children.end());
  if (children.size() != count) {
    tree->setChildren(children);
  }
  for (const auto &child : children) {
    removeEverywhere(child, node);
  }
}

// One element of a filled constant, read from the evaluation's memory
ASTNode constantElement(const FilledGlobal &global, const char *bytes,
                        const std::shared_ptr<DeclarationNode> &decl) {
  const std::string fileStr = decl->getFilename();
  const char *file = fileStr.c_str();
  const int line = decl->getLine();
  switch (global.kind) {
  case FilledGlobal::Kind::Switch:
    return std::make_shared<ValueNode>(*bytes != 0, file, line);
  case FilledGlobal::Kind::Integer: {
    int64_t value = 0;
    switch (global.elementSize) {
    case 1:
      value = *reinterpret_cast<const int8_t *>(bytes);
      break;
    case 2:
      value = *reinterpret_cast<const int16_t *>(bytes);
      break;
    case 4:
      value = *reinterpret_cast<const int32_t *>(bytes);
      break;
    case 8:
      value = *reinterpret_cast<const int64_t *>(bytes);
      break;
    default:
      return nullptr;
    }
    return std::make_shared<ValueNode>(value, file, line);
  }
  case FilledGlobal::Kind::Float:
    return std::make_shared<ValueNode>(
        static_cast<double>(*reinterpret_cast<const float *>(bytes)), file,
        line);
  case FilledGlobal::Kind::Double:
    return std::make_shared<ValueNode>(*reinterpret_cast<const double *>(bytes),
                                       file, line);
  case FilledGlobal::Kind::Other:
    break;
  }
  return nullptr;
}

// The compileChecks declared at the root of the tree
std::vector<std::shared_ptr<DeclarationNode>> compileChecks(ASTNode root) {
  std::vector<std::shared_ptr<DeclarationNode>> checks;
  for (const auto &child : root->getChildren()) {
    if (child->getNodeType() == AST::Declaration &&
        std::static_pointer_cast<DeclarationNode>(child)->getEntityType() ==
            "compileCheck") {
      checks.push_back(std::static_pointer_cast<DeclarationNode>(child));
    }
  }
  return checks;
}

// The streams of a check's condition, each computing one Switch
std::vector<ASTNode> checkConditions(const std::shared_ptr<DeclarationNode> &check) {
  auto condition = check->getPropertyValue("condition");
  if (!condition || condition->getNodeType() != AST::List) {
    return {};
  }
  return condition->getChildren();
}

// The hidden constant that a check's condition `index` writes
std::string checkConditionName(const std::string &check, size_t index) {
  return check + "_Condition" + std::to_string(index);
}

std::shared_ptr<DeclarationNode> rootConstant(const std::string &name,
                                              ASTNode root) {
  for (const auto &child : root->getChildren()) {
    if ((child->getNodeType() == AST::Declaration ||
         child->getNodeType() == AST::ArrayDeclaration) &&
        std::static_pointer_cast<DeclarationNode>(child)->getName() == name) {
      auto decl = std::static_pointer_cast<DeclarationNode>(child);
      if (decl->getEntityType() == "constant") {
        return decl;
      }
    }
  }
  return nullptr;
}

// compileCheck X { condition: [ [A, 3] >> Less(); ] } becomes
//   constant X_Condition0 { type: UInt8 }
//   [A, 3] >> Less() >> X_Condition0;
// so the constant fills compute, and so evaluate, the condition. The
// stream moves to the root, and the condition names the constant instead.
void lowerCompileChecks(ASTNode root) {
  if (!root) {
    return;
  }
  for (const auto &check : compileChecks(root)) {
    auto condition = check->getPropertyValue("condition");
    if (!condition || condition->getNodeType() != AST::List) {
      continue;
    }
    const auto conditions = condition->getChildren();
    std::vector<ASTNode> names;
    for (size_t i = 0; i < conditions.size(); ++i) {
      const std::string name = checkConditionName(check->getName(), i);
      const std::string fileName = conditions[i]->getFilename();
      const char *file = fileName.c_str();
      const int line = conditions[i]->getLine();
      names.push_back(std::make_shared<EntityNode>(name, file, line));
      if (conditions[i]->getNodeType() == AST::Entity &&
          ASTQuery::getNodeName(conditions[i]) == name) {
        continue; // Lowered already (a tree from the cache)
      }
      auto properties = std::make_shared<ListNode>(file, line);
      // A constant is a number: 1 when the condition is on
      properties->addChild(std::make_shared<PropertyNode>(
          "type", std::make_shared<EntityNode>("UInt8", file, line), file,
          line));
      root->addChild(std::make_shared<DeclarationNode>(name, "constant",
                                                       properties, file, line));
      auto destination = std::make_shared<EntityNode>(name, file, line);
      ASTNode source = conditions[i];
      if (source->getNodeType() == AST::Stream) {
        auto last = std::static_pointer_cast<StreamNode>(source);
        while (last->getRight() &&
               last->getRight()->getNodeType() == AST::Stream) {
          last = std::static_pointer_cast<StreamNode>(last->getRight());
        }
        if (last->getRight()) {
          last->setRight(std::make_shared<StreamNode>(
              last->getRight(), destination, file, line));
        } else {
          last->setRight(destination);
        }
        root->addChild(source);
      } else {
        root->addChild(
            std::make_shared<StreamNode>(source, destination, file, line));
      }
    }
    auto list = std::make_shared<ListNode>(condition->getFilename().c_str(),
                                           condition->getLine());
    for (const auto &name : names) {
      list->addChild(name);
    }
    check->setPropertyValue("condition", list);
    // The resolver replaces the constants in `values` with what they hold,
    // so the report keeps their names
    auto listed = check->getPropertyValue("values");
    if (listed && listed->getNodeType() == AST::List &&
        !check->getCompilerProperty("valueNames")) {
      auto valueNames = std::make_shared<ListNode>(
          listed->getFilename().c_str(), listed->getLine());
      for (const auto &item : listed->getChildren()) {
        valueNames->addChild(std::make_shared<ValueNode>(
            ASTQuery::getNodeName(item), item->getFilename().c_str(),
            item->getLine()));
      }
      check->setCompilerProperty("valueNames", valueNames);
    }
  }
}

std::string describeValue(const ASTNode &value) {
  if (!value) {
    return "?";
  }
  if (value->getNodeType() == AST::List) {
    std::string text = "[";
    for (const auto &member : value->getChildren()) {
      text += (text.size() > 1 ? ", " : "") + describeValue(member);
    }
    return text + "]";
  }
  if (value->getNodeType() == AST::Switch) {
    return std::static_pointer_cast<ValueNode>(value)->getSwitchValue() ? "on"
                                                                        : "off";
  }
  if (value->getNodeType() == AST::Int || value->getNodeType() == AST::Real ||
      value->getNodeType() == AST::String) {
    return std::static_pointer_cast<ValueNode>(value)->toString();
  }
  return "?";
}

// Reports each check whose condition is off. A condition that was not
// evaluated (it reads something not known while compiling) is an error: a
// check never runs on the target. Its stream goes either way.
bool reportCompileChecks(ASTNode root,
                         const std::set<std::string> &evaluated,
                         const std::map<std::string, std::string> &deferred) {
  bool passed = true;
  for (const auto &check : compileChecks(root)) {
    const std::string where =
        check->getFilename() + ":" + std::to_string(check->getLine()) + " ";
    auto severity = check->getPropertyValue("severity");
    const bool warning =
        severity && severity->getNodeType() == AST::String &&
        std::static_pointer_cast<ValueNode>(severity)->getStringValue() ==
            "warning";
    std::string message = "(no message)";
    auto messageNode = check->getPropertyValue("message");
    if (messageNode && messageNode->getNodeType() == AST::String) {
      message = std::static_pointer_cast<ValueNode>(messageNode)->getStringValue();
    }
    const auto conditions = checkConditions(check);
    if (conditions.empty()) {
      LOG_ERROR() << where << "compileCheck '" << check->getName()
                  << "' has no condition" << std::endl;
      passed = false;
    }
    for (size_t i = 0; i < conditions.size(); ++i) {
      const std::string name = checkConditionName(check->getName(), i);
      auto constant = rootConstant(name, root);
      if (!evaluated.count(name) || !constant) {
        auto reason = deferred.find(name);
        LOG_ERROR() << where << "compileCheck '" << check->getName()
                    << "' can't be checked while compiling: its condition "
                    << (reason != deferred.end()
                            ? reason->second
                            : std::string("could not be computed on its own"))
                    << std::endl;
        passed = false;
        for (const auto &child : root->getChildren()) {
          if (child->getNodeType() == AST::Stream &&
              ASTQuery::getNodeName(streamDestination(
                  std::static_pointer_cast<StreamNode>(child))) == name) {
            removeEverywhere(root, child);
            break;
          }
        }
        continue;
      }
      auto value = constant->getPropertyValue("value");
      const bool on =
          value &&
          ((value->getNodeType() == AST::Switch &&
            std::static_pointer_cast<ValueNode>(value)->getSwitchValue()) ||
           (value->getNodeType() == AST::Int &&
            std::static_pointer_cast<ValueNode>(value)->getIntValue() != 0));
      if (on) {
        continue;
      }
      std::string values;
      auto valueNames = check->getCompilerProperty("valueNames");
      if (valueNames && valueNames->getNodeType() == AST::List) {
        for (const auto &item : valueNames->getChildren()) {
          const std::string name =
              std::static_pointer_cast<ValueNode>(item)->getStringValue();
          auto constant = rootConstant(name, root);
          values += (values.empty() ? " (" : ", ") + name + " = " +
                    describeValue(constant ? constant->getPropertyValue("value")
                                           : nullptr);
        }
        if (!values.empty()) {
          values += ")";
        }
      }
      auto listed = check->getPropertyValue("values");
      if (values.empty() && listed && listed->getNodeType() == AST::List) {
        for (const auto &item : listed->getChildren()) {
          auto resolved = ASTFunctions::resolveConstant(item, {}, root);
          values += (values.empty() ? " (" : ", ") +
                    ASTQuery::getNodeName(item) + " = " +
                    describeValue(resolved);
        }
        if (!values.empty()) {
          values += ")";
        }
      }
      const std::string which =
          conditions.size() > 1 ? " [condition " + std::to_string(i + 1) + "]"
                                : "";
      if (warning) {
        LOG_WARNING() << where << "compileCheck '" << check->getName()
                      << "': " << message << which << values << std::endl;
      } else {
        LOG_ERROR() << where << "compileCheck '" << check->getName()
                    << "' failed: " << message << which << values << std::endl;
        passed = false;
      }
    }
  }
  return passed;
}
} // namespace

bool StrideEnvironment::evaluateConstantFills(ASTNode root) {
  if (!root) {
    return true;
  }
  std::set<std::string> evaluated;
  // Why a fill runs at load time instead, by constant
  std::map<std::string, std::string> deferred;
  auto finish = [&]() { return reportCompileChecks(root, evaluated, deferred); };
  if (!m_evaluateConstants) {
    if (!compileChecks(root).empty()) {
      LOG_WARNING() << "compileChecks are not checked: constant evaluation "
                       "is off"
                    << std::endl;
    }
    // Nothing is evaluated, so every check would be an error; drop them
    for (const auto &check : compileChecks(root)) {
      for (size_t i = 0; i < checkConditions(check).size(); ++i) {
        const std::string name = checkConditionName(check->getName(), i);
        for (const auto &child : root->getChildren()) {
          if (child->getNodeType() == AST::Stream &&
              ASTQuery::getNodeName(streamDestination(
                  std::static_pointer_cast<StreamNode>(child))) == name) {
            removeEverywhere(root, child);
            break;
          }
        }
      }
    }
    return true;
  }
  // The streams that fill constants, in order: top-level streams, then each
  // domain's onLoad
  struct Fill {
    ASTNode container;
    std::shared_ptr<StreamNode> stream;
    std::shared_ptr<DeclarationNode> constant;
  };
  std::vector<Fill> fills;
  std::set<std::string> filled;
  std::string frameworksFolder = m_strideRoot + "/frameworks/";
  std::replace(frameworksFolder.begin(), frameworksFolder.end(), '\\', '/');
  auto collect = [&](const ASTNode &container,
                     const std::vector<ASTNode> &nodes) {
    for (const auto &node : nodes) {
      if (node->getNodeType() != AST::Stream) {
        continue;
      }
      auto stream = std::static_pointer_cast<StreamNode>(node);
      auto destination = streamDestination(stream);
      if (!destination || destination->getNodeType() != AST::Entity) {
        continue;
      }
      const std::string name = ASTQuery::getNodeName(destination);
      auto constant = unfilledConstant(name, root);
      if (!constant || filled.count(name)) {
        continue;
      }
      const std::string read =
          runtimeRead(stream, root, filled, destination);
      if (!read.empty()) {
        LOG_DEBUG() << "Constant " << name << " is filled at load time: its "
                    << "stream reads " << read << std::endl;
        deferred[name] = "reads " + read;
        continue;
      }
      std::set<std::string> visited;
      const std::string impure =
          impureCall(stream, root, visited, frameworksFolder);
      if (!impure.empty()) {
        LOG_DEBUG() << "Constant " << name << " is filled at load time: its "
                    << "stream calls " << impure
                    << ", a platform module that is not pure: on" << std::endl;
        deferred[name] = "calls " + impure +
                         ", a platform module that is not pure: on";
        continue;
      }
      fills.push_back({container, stream, constant});
      filled.insert(name);
    }
  };
  collect(root, root->getChildren());
  for (const auto &child : root->getChildren()) {
    if (child->getNodeType() != AST::Declaration) {
      continue;
    }
    auto decl = std::static_pointer_cast<DeclarationNode>(child);
    auto onLoad = decl->getPropertyValue("onLoad");
    if (onLoad && onLoad->getNodeType() == AST::List) {
      collect(onLoad, onLoad->getChildren());
    }
  }
  if (fills.empty()) {
    return finish();
  }

  // Compile the fill streams alone, with the constants they use as globals
  StrideEnvironment evaluation(m_strideRoot);
  evaluation.m_cacheObjectCode = false;
  evaluation.m_cacheBitcode = false;
  evaluation.initializeJIT();
  StrideCompiler &state = evaluation.mStrideEnv;
  state.m_tree = root;
  state.registerDataTypes(root);
  ScopeStack rootScope = {{nullptr, root->getChildren()}};
  state.m_intanceTree = CodeAnalysis::getStateStructInformation({}, root);
  state.buildStateStructTypes(state.m_intanceTree, rootScope, root);
  // Fills are computed now, on the host, whatever the program targets.
  std::vector<ASTNode> frameworkScope;
  {
    declarePlatformModules(hostPlatformMembers(), frameworkScope, state);
    for (const auto &child : root->getChildren()) {
      if (child->getNodeType() == AST::Declaration ||
          child->getNodeType() == AST::ArrayDeclaration) {
        auto decl = std::static_pointer_cast<DeclarationNode>(child);
        if (decl->getEntityType() == "platformModule" ||
            decl->getEntityType() == "platformEntity") {
          StrideGenerator::generatePlatformFunctionSignature(
              decl, frameworkScope, state);
        } else if (decl->getEntityType() == "constant") {
          state.createGlobal(decl);
        }
      }
    }
  }
  std::vector<ASTNode> streams;
  for (const auto &fill : fills) {
    streams.push_back(fill.stream);
  }
  const std::string functionName = "__constant_fill";
  if (!StrideGenerator::generateStreamsFunction(functionName, streams, root,
                                                state, nullptr,
                                                "constant fill",
                                                &frameworkScope)) {
    LOG_ERROR() << "The streams that fill constants could not be compiled "
                   "on their own; they run at load time"
                << std::endl;
    return finish();
  }
  // The filled constants must survive optimization and be found by name
  std::map<std::string, FilledGlobal> globals;
  for (const auto &fill : fills) {
    auto global = state.getGlobal(fill.constant->getName()).first;
    if (auto *variable =
            llvm::dyn_cast_or_null<llvm::GlobalVariable>(global)) {
      variable->setLinkage(llvm::GlobalValue::ExternalLinkage);
      globals[fill.constant->getName()] =
          describeGlobal(variable, evaluation.getDataLayout());
    }
  }
  if (!evaluation.compileInMemory()) {
    LOG_ERROR() << "The streams that fill constants could not be compiled; "
                   "they run at load time"
                << std::endl;
    return finish();
  }
  auto function = evaluation.getFunction(functionName);
  if (!function) {
    llvm::consumeError(function.takeError());
    return finish();
  }
  function->toPtr<void (*)()>()();

  // The results become the constants' values; the streams go
  for (const auto &fill : fills) {
    const std::string name = fill.constant->getName();
    auto found = globals.find(name);
    if (found == globals.end()) {
      continue;
    }
    const FilledGlobal &global = found->second;
    const char *bytes = evaluation.getGlobal<char>(global.symbol);
    if (!bytes || global.elementSize == 0) {
      continue;
    }
    ASTNode value;
    if (global.array) {
      auto list = std::make_shared<ListNode>(
          fill.constant->getFilename().c_str(), fill.constant->getLine());
      bool complete = true;
      for (uint64_t i = 0; complete && i < global.count; ++i) {
        auto item = constantElement(global, bytes + i * global.elementSize,
                                    fill.constant);
        if (!item) {
          complete = false;
        } else {
          list->addChild(item);
        }
      }
      if (complete) {
        value = list;
      }
    } else {
      value = constantElement(global, bytes, fill.constant);
    }
    if (!value) {
      continue;
    }
    fill.constant->setPropertyValue("value", value);
    std::vector<ASTNode> children = fill.container->getChildren();
    children.erase(std::remove(children.begin(), children.end(),
                               ASTNode(fill.stream)),
                   children.end());
    fill.container->setChildren(children);
    // Preprocessing also lists top-level streams in their domain's stages
    removeEverywhere(root, fill.stream);
    evaluated.insert(name);
  }
  bool foldedOutOfBounds = false;
  if (!evaluated.empty()) {
    foldConstantReads(root, root, evaluated, m_validate, foldedOutOfBounds);
  }
  if (!finish()) {
    return false;
  }
  return !foldedOutOfBounds;
}

void StrideEnvironment::optimizeModule() {
  snapshotStateDefaults();
  m_moduleOptimized = true;
  if (m_optimizeCode && m_optimizationLevel > 0) {
#if LLVM_VERSION_MAJOR >= 17
    // New Pass Manager
    llvm::LoopAnalysisManager LAM;
    llvm::FunctionAnalysisManager FAM;
    llvm::CGSCCAnalysisManager CGAM;
    llvm::ModuleAnalysisManager MAM;

    llvm::PassBuilder PB;

    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CGAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);

    llvm::OptimizationLevel optLevel = llvm::OptimizationLevel::O2;
    if (m_optimizationLevel == 1) {
      optLevel = llvm::OptimizationLevel::O1;
    } else if (m_optimizationLevel == 3) {
      optLevel = llvm::OptimizationLevel::O3;
    }

    llvm::ModulePassManager MPM =
        PB.buildPerModuleDefaultPipeline(optLevel);

    MPM.run(*mStrideEnv.TheModule, MAM);
#else
    // Legacy Pass Manager
    std::unique_ptr<llvm::legacy::FunctionPassManager> TheFPM;
    TheFPM = std::make_unique<llvm::legacy::FunctionPassManager>(
        mStrideEnv.TheModule.get());

    { // Potential for loop vectorization?
      // From:
      // https://discourse.llvm.org/t/how-to-generate-ir-so-that-the-loop-vectorizer-can-vectorize-it/69096
      //      llvm::LoopAnalysisManager     lam;
      //      llvm::FunctionAnalysisManager fam;
      //      llvm::CGSCCAnalysisManager    cgam;
      //      llvm::ModuleAnalysisManager   mam;
      //      llvm::PassBuilder pb;
      //      pb.registerModuleAnalyses(mam);
      //      pb.registerCGSCCAnalyses(cgam);
      //      pb.registerFunctionAnalyses(fam);
      //      pb.registerLoopAnalyses(lam);
      //      pb.crossRegisterProxies(lam, fam, cgam, mam);
      //      llvm::ModulePassManager mpm =
      //      pb.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2);
      //      mpm.addPass(llvm::createModuleToFunctionPassAdaptor(llvm::LoopVectorizePass()));
      //      mpm.run(*data->module, mam);
    }

    // Do simple "peephole" optimizations and bit-twiddling optzns.
    TheFPM->add(llvm::createInstructionCombiningPass());
    // Reassociate expressions.
    TheFPM->add(llvm::createReassociatePass());
    // Eliminate Common SubExpressions.
    TheFPM->add(llvm::createGVNPass());
    // Simplify the control flow graph (deleting unreachable blocks, etc).
    TheFPM->add(llvm::createCFGSimplificationPass());

    TheFPM->doInitialization();

    for (auto &F : *mStrideEnv.TheModule) {
      TheFPM->run(F);
    }
#endif
  }
  if (Logger::isDebugEnabled() && mStrideEnv.TheModule) {
    std::string s;
    llvm::raw_string_ostream rso(s);
    mStrideEnv.TheModule->print(rso, nullptr);
    LOG_DEBUG() << rso.str() << "\n";
  }
}

bool StrideEnvironment::generateStandaloneFunction(std::string funcName,
                                                   ScopeStack &scope,
                                                   ASTNode tree) {
  auto func = StrideGenerator::generateStandaloneFunction(funcName, tree, scope,
                                                          mStrideEnv);
  if (!func) {
    return false;
  }

  m_moduleOptimized = false;
  return true;
}

static void writeConstantToBuffer(llvm::Constant *C, char *buffer,
                                  const llvm::DataLayout &DL) {
  if (!C || !buffer) {
    return;
  }
  if (llvm::isa<llvm::ConstantAggregateZero>(C)) {
    size_t sz = DL.getTypeAllocSize(C->getType());
    memset(buffer, 0, sz);
    return;
  }
  if (auto *CI = llvm::dyn_cast<llvm::ConstantInt>(C)) {
    size_t sz = DL.getTypeAllocSize(CI->getType());
    uint64_t val = CI->getZExtValue();
    memcpy(buffer, &val, sz);
  } else if (auto *CFP = llvm::dyn_cast<llvm::ConstantFP>(C)) {
    size_t sz = DL.getTypeAllocSize(CFP->getType());
    llvm::APInt api = CFP->getValueAPF().bitcastToAPInt();
    memcpy(buffer, api.getRawData(), sz);
  } else if (auto *CS = llvm::dyn_cast<llvm::ConstantStruct>(C)) {
    auto *ST = CS->getType();
    const llvm::StructLayout *SL = DL.getStructLayout(ST);
    for (unsigned i = 0; i < CS->getNumOperands(); ++i) {
      auto *op = llvm::cast<llvm::Constant>(CS->getOperand(i));
      uint64_t offset = SL->getElementOffset(i);
      writeConstantToBuffer(op, buffer + offset, DL);
    }
  } else if (auto *CA = llvm::dyn_cast<llvm::ConstantArray>(C)) {
    llvm::Type *elemTy = CA->getType()->getElementType();
    size_t elemSz = DL.getTypeAllocSize(elemTy);
    for (unsigned i = 0; i < CA->getNumOperands(); ++i) {
      auto *op = llvm::cast<llvm::Constant>(CA->getOperand(i));
      writeConstantToBuffer(op, buffer + (i * elemSz), DL);
    }
  } else if (auto *CDA = llvm::dyn_cast<llvm::ConstantDataArray>(C)) {
    llvm::StringRef raw = CDA->getRawDataValues();
    memcpy(buffer, raw.data(), raw.size());
  } else if (C->getType()->isPointerTy()) {
    llvm::Constant *target = C;
    if (auto *CE = llvm::dyn_cast<llvm::ConstantExpr>(target)) {
      if (CE->getOpcode() == llvm::Instruction::GetElementPtr) {
        target = CE->getOperand(0);
      }
    }
    if (auto *GV = llvm::dyn_cast<llvm::GlobalVariable>(target)) {
      if (GV->hasInitializer()) {
        if (auto *CDS =
                llvm::dyn_cast<llvm::ConstantDataSequential>(GV->getInitializer())) {
          static std::unordered_set<std::string> s_stringPool;
          static std::mutex s_poolMutex;
          std::string strVal = CDS->getAsString().str();
          const char *internedPtr = nullptr;
          {
            std::lock_guard<std::mutex> lock(s_poolMutex);
            auto [it, _] = s_stringPool.insert(std::move(strVal));
            internedPtr = it->c_str();
          }
          size_t ptrSz = DL.getTypeAllocSize(C->getType());
          memcpy(buffer, &internedPtr, ptrSz);
        }
      }
    }
  }
}

const llvm::DataLayout *StrideEnvironment::getDataLayout() const {
  if (m_dataLayout) {
    return &*m_dataLayout;
  }
  if (JIT) {
    m_dataLayout = JIT->getDataLayout();
    return &*m_dataLayout;
  }
  if (mStrideEnv.TheModule) {
    m_dataLayout = mStrideEnv.TheModule->getDataLayout();
    return &*m_dataLayout;
  }
  return nullptr;
}

void StrideEnvironment::snapshotStateDefaults() {
  const auto *DL = getDataLayout();
  if (!DL) {
    return;
  }
  for (auto &[instance, info] : mStrideEnv.stateStructMap) {
    if (!info.defaultBytes.empty() || !info.defaultConstant ||
        info.allocSize == 0) {
      continue;
    }
    info.defaultBytes.assign(info.allocSize, 0);
    writeConstantToBuffer(info.defaultConstant, info.defaultBytes.data(), *DL);
  }
}

size_t StrideEnvironment::getStateAlignment(const std::string &funcName) const {
  const auto *info = mStrideEnv.getStateStructInfo(funcName);
  size_t alignment = 1;
  if (info && info->structType) {
    if (const auto *DL = getDataLayout()) {
      alignment = DL->getABITypeAlign(info->structType).value();
    }
  }
  return std::max<size_t>(alignment, getCacheLine());
}

size_t StrideEnvironment::getStateAllocSize(const std::string &funcName) const {
  const auto *info = mStrideEnv.getStateStructInfo(funcName);
  if (!info || info->allocSize == 0) {
    return 0;
  }
  const size_t alignment = getStateAlignment(funcName);
  return (info->allocSize + alignment - 1) / alignment * alignment;
}

// Host state blocks are aligned to at least the cache line (see
// getStateAlignment), so allocation and release use the aligned allocator.
static void *allocateAligned(size_t size, size_t alignment) {
  alignment = std::max<size_t>(alignment, alignof(std::max_align_t));
  size = (size + alignment - 1) / alignment * alignment;
#if defined(_MSC_VER)
  return _aligned_malloc(size, alignment);
#else
  return std::aligned_alloc(alignment, size);
#endif
}

static void freeAligned(void *ptr) {
#if defined(_MSC_VER)
  _aligned_free(ptr);
#else
  std::free(ptr);
#endif
}

void *StrideEnvironment::allocateState(const std::string &funcName) {
  const auto *info = mStrideEnv.getStateStructInfo(funcName);
  if (!info || !info->structType || info->allocSize == 0) {
    return nullptr;
  }
  const size_t size = getStateAllocSize(funcName);
  void *mem = allocateAligned(size, getStateAlignment(funcName));
  if (!mem) {
    return nullptr;
  }
  memset(mem, 0, size);
  if (!info->defaultBytes.empty()) {
    size_t copySize = info->defaultBytes.size() < info->allocSize
                          ? info->defaultBytes.size()
                          : info->allocSize;
    memcpy(mem, info->defaultBytes.data(), copySize);
  } else if (info->defaultConstant && mStrideEnv.TheModule) {
    // Module not yet optimized or handed to the JIT: constant is still valid.
    const auto *DL = getDataLayout();
    if (DL) {
      writeConstantToBuffer(info->defaultConstant, static_cast<char *>(mem),
                            *DL);
    }
  }
  return mem;
}

std::shared_ptr<void>
StrideEnvironment::allocateSharedState(const std::string &funcName) {
  void *ptr = allocateState(funcName);
  if (!ptr) {
    return nullptr;
  }
  return std::shared_ptr<void>(ptr, [this](void *p) { deallocateState(p); });
}

void StrideEnvironment::deallocateState(void *statePtr) {
  if (statePtr) {
    freeAligned(statePtr);
  }
}

bool StrideEnvironment::hasState(const std::string &funcName) const {
  const auto *info = mStrideEnv.getStateStructInfo(funcName);
  return info && info->structType != nullptr;
}

size_t StrideEnvironment::getStateSize(const std::string &funcName) const {
  const auto *info = mStrideEnv.getStateStructInfo(funcName);
  if (!info || !info->structType) {
    return 0;
  }
  return info->allocSize;
}

std::vector<StrideEnvironment::StateField>
StrideEnvironment::getStateFields(const std::string &funcName) const {
  std::vector<StateField> fields;
  const auto *info = mStrideEnv.getStateStructInfo(funcName);
  if (!info || !info->structType) {
    return fields;
  }
  const auto *DL = getDataLayout();
  for (const auto &[name, index] : info->varIndices) {
    if (index >= info->fieldOffsets.size() ||
        index >= info->structType->getNumElements()) {
      continue;
    }
    StateField field;
    field.name = name;
    field.offset = info->fieldOffsets[index];
    llvm::Type *type = info->structType->getElementType(index);
    if (type->isArrayTy()) {
      field.count = type->getArrayNumElements();
      type = type->getArrayElementType();
    }
    if (type->isIntegerTy(1)) {
      field.kind = StateField::Kind::Switch;
    } else if (type->isIntegerTy()) {
      field.kind = StateField::Kind::Integer;
    } else if (type->isFloatingPointTy()) {
      field.kind = StateField::Kind::Real;
    } else if (type->isStructTy() &&
               const_cast<StrideCompiler &>(mStrideEnv).isStringType(type)) {
      field.kind = StateField::Kind::String;
    }
    if (index < info->fieldAllocSizes.size() && field.count > 0) {
      field.elementSize = info->fieldAllocSizes[index] / field.count;
    }
    if (field.elementSize == 0 && DL) {
      field.elementSize = DL->getTypeAllocSize(type);
    }
    // A String's character buffer is part of the String, not a field of its
    // own
    const std::string charsSuffix = StrideCompiler::stringCharsName("");
    if (name.size() > charsSuffix.size() &&
        name.compare(name.size() - charsSuffix.size(), charsSuffix.size(),
                     charsSuffix) == 0 &&
        info->varIndices.count(
            name.substr(0, name.size() - charsSuffix.size()))) {
      continue;
    }
    if (field.kind == StateField::Kind::String) {
      auto charsIt = info->varIndices.find(StrideCompiler::stringCharsName(name));
      if (charsIt != info->varIndices.end() &&
          charsIt->second < info->fieldOffsets.size()) {
        llvm::Type *charsType =
            info->structType->getElementType(charsIt->second);
        if (charsType->isArrayTy() &&
            charsType->getArrayElementType()->isArrayTy()) {
          charsType = charsType->getArrayElementType();
        }
        if (charsType->isArrayTy()) {
          field.charsOffset = info->fieldOffsets[charsIt->second];
          field.capacity = charsType->getArrayNumElements();
        }
      }
    }
    fields.push_back(field);
  }
  std::sort(fields.begin(), fields.end(),
            [](const StateField &a, const StateField &b) {
              return a.offset < b.offset;
            });
  return fields;
}

StateLayout StrideEnvironment::getStateLayout(const std::string &domain) const {
  StateLayout layout;
  layout.domain = domain;
  layout.targetTriple = m_targetTriple;
  const auto *info = mStrideEnv.getStateStructInfo(domain);
  const auto *DL = getDataLayout();
  if (!info || !info->structType || !DL) {
    return layout;
  }
  layout.littleEndian = DL->isLittleEndian();
  layout.pointerSize = DL->getPointerSize();
  layout.size = info->allocSize;
  layout.alignment = getStateAlignment(domain);

  // Where a String's length sits inside its {pointer, length} view
  uint64_t lengthOffset = 0;
  uint64_t lengthSize = 0;
  auto stringIt = mStrideEnv.typesMap.find(DataTypes::String);
  if (stringIt != mStrideEnv.typesMap.end()) {
    if (auto *view = llvm::dyn_cast<llvm::StructType>(stringIt->second)) {
      if (view->getNumElements() == 2) {
        lengthOffset = DL->getStructLayout(view)->getElementOffset(1);
        lengthSize = DL->getTypeStoreSize(view->getElementType(1));
      }
    }
  }

  for (const StateField &stateField : getStateFields(domain)) {
    StateLayout::Field field;
    field.name = stateField.name;
    field.offset = stateField.offset;
    field.count = stateField.count;
    field.elementSize = stateField.elementSize;
    field.charsOffset = stateField.charsOffset;
    field.capacity = stateField.capacity;
    switch (stateField.kind) {
    case StateField::Kind::Switch:
      field.kind = StateLayout::Field::Kind::Switch;
      field.valueSize = 1;
      break;
    case StateField::Kind::Integer:
      field.kind = StateLayout::Field::Kind::Integer;
      break;
    case StateField::Kind::Real:
      field.kind = StateLayout::Field::Kind::Real;
      break;
    case StateField::Kind::String:
      field.kind = StateLayout::Field::Kind::String;
      field.lengthOffset = lengthOffset;
      field.lengthSize = lengthSize;
      break;
    default:
      break;
    }
    // The value's own width, from the struct's element type
    auto indexIt = info->varIndices.find(stateField.name);
    if (indexIt != info->varIndices.end() &&
        indexIt->second < info->structType->getNumElements()) {
      llvm::Type *type = info->structType->getElementType(indexIt->second);
      if (type->isArrayTy()) {
        type = type->getArrayElementType();
      }
      if (field.kind == StateLayout::Field::Kind::Integer ||
          field.kind == StateLayout::Field::Kind::Real) {
        field.valueSize = DL->getTypeStoreSize(type);
      }
    }
    // An integer's sign comes from its declared data type (UInt8, Int16)
    if (field.kind == StateLayout::Field::Kind::Integer && mStrideEnv.m_tree) {
      if (auto decl = ASTQuery::findDeclarationByName(stateField.name, {},
                                                      mStrideEnv.m_tree)) {
        const std::string typeName = StrideCompiler::getDataTypeName(decl);
        if (!typeName.empty()) {
          auto info = const_cast<StrideCompiler &>(mStrideEnv)
                          .getDataTypeInfo(typeName);
          if (info.valid()) {
            field.isSigned = info.isSigned;
          }
        }
      }
    }
    layout.fields.push_back(field);
  }
  return layout;
}

std::vector<StateLayout> StrideEnvironment::getStateLayouts() const {
  std::vector<StateLayout> layouts;
  for (const auto &[instance, info] : mStrideEnv.stateStructMap) {
    if (!instance || !info.structType || info.allocSize == 0 ||
        instance->getNodeType() != AST::Declaration) {
      continue;
    }
    auto decl = std::static_pointer_cast<DeclarationNode>(instance);
    const std::string &type = decl->getEntityType();
    if (type != "domain" && type != "_domainDefinition") {
      continue;
    }
    layouts.push_back(getStateLayout(decl->getName()));
  }
  return layouts;
}

ProgramLayout StrideEnvironment::getProgramLayout() const {
  ProgramLayout program;
  program.targetTriple = m_targetTriple;
  program.domains = getStateLayouts();
  const auto *DL = getDataLayout();
  if (!DL) {
    return program;
  }
  program.littleEndian = DL->isLittleEndian();
  program.pointerSize = DL->getPointerSize();
  auto &compiler = const_cast<StrideCompiler &>(mStrideEnv);

  uint64_t lengthOffset = 0;
  uint64_t lengthSize = 0;
  auto stringIt = compiler.typesMap.find(DataTypes::String);
  if (stringIt != compiler.typesMap.end()) {
    if (auto *view = llvm::dyn_cast<llvm::StructType>(stringIt->second)) {
      if (view->getNumElements() == 2) {
        lengthOffset = DL->getStructLayout(view)->getElementOffset(1);
        lengthSize = DL->getTypeStoreSize(view->getElementType(1));
      }
    }
  }
  const std::string charsSuffix = StrideCompiler::stringCharsName("");
  for (const auto &[name, global] : compiler.globals()) {
    auto *variable = llvm::dyn_cast_or_null<llvm::GlobalVariable>(global.first);
    // Constants are not state; a String's characters belong to the String
    if (!variable || variable->isConstant() ||
        (name.size() > charsSuffix.size() &&
         name.compare(name.size() - charsSuffix.size(), charsSuffix.size(),
                      charsSuffix) == 0)) {
      continue;
    }
    GlobalLayout entry;
    entry.symbol = variable->getName().str();
    llvm::Type *type = variable->getValueType();
    entry.size = DL->getTypeAllocSize(type);
    auto &field = entry.field;
    field.name = name;
    if (type->isArrayTy()) {
      field.count = type->getArrayNumElements();
      type = type->getArrayElementType();
    }
    field.elementSize = DL->getTypeAllocSize(type);
    if (type->isIntegerTy(1)) {
      field.kind = StateLayout::Field::Kind::Switch;
      field.valueSize = 1;
    } else if (type->isIntegerTy()) {
      field.kind = StateLayout::Field::Kind::Integer;
      field.valueSize = DL->getTypeStoreSize(type);
    } else if (type->isFloatingPointTy()) {
      field.kind = StateLayout::Field::Kind::Real;
      field.valueSize = DL->getTypeStoreSize(type);
    } else if (compiler.isStringType(type)) {
      field.kind = StateLayout::Field::Kind::String;
      field.lengthOffset = lengthOffset;
      field.lengthSize = lengthSize;
      auto chars = compiler.getGlobal(StrideCompiler::stringCharsName(name));
      if (auto *charsVar =
              llvm::dyn_cast_or_null<llvm::GlobalVariable>(chars.first)) {
        entry.charsSymbol = charsVar->getName().str();
        llvm::Type *charsType = charsVar->getValueType();
        if (charsType->isArrayTy() &&
            charsType->getArrayElementType()->isArrayTy()) {
          charsType = charsType->getArrayElementType();
        }
        if (charsType->isArrayTy()) {
          field.capacity = charsType->getArrayNumElements();
        }
      }
    }
    if (field.kind == StateLayout::Field::Kind::Integer && compiler.m_tree) {
      if (auto decl =
              ASTQuery::findDeclarationByName(name, {}, compiler.m_tree)) {
        const std::string typeName = StrideCompiler::getDataTypeName(decl);
        if (!typeName.empty()) {
          auto info = compiler.getDataTypeInfo(typeName);
          if (info.valid()) {
            field.isSigned = info.isSigned;
          }
        }
      }
    }
    program.globals.push_back(entry);
  }
  std::sort(program.globals.begin(), program.globals.end(),
            [](const GlobalLayout &a, const GlobalLayout &b) {
              return a.field.name < b.field.name;
            });
  return program;
}

// Writes value into the String at slot, a field of the state at statePtr
// (element arrayIdx of an array of strings). A String with its own
// character buffer (<name>__chars) gets a copy of the characters, cut off at
// its maxSize, so the state never points into the caller's memory.
static bool storeStateString(const StrideCompiler::StateStructInfo &info,
                             void *statePtr, const std::string &name,
                             char *slot, std::optional<size_t> arrayIdx,
                             StrideStringView value) {
  auto *view = reinterpret_cast<StrideStringView *>(slot);
  *view = value;
  auto charsIt = info.varIndices.find(StrideCompiler::stringCharsName(name));
  if (charsIt == info.varIndices.end() ||
      charsIt->second >= info.fieldOffsets.size()) {
    return true;
  }
  llvm::Type *charsType = info.structType->getElementType(charsIt->second);
  char *chars = static_cast<char *>(statePtr) + info.fieldOffsets[charsIt->second];
  if (arrayIdx.has_value()) {
    if (!charsType->isArrayTy() ||
        !charsType->getArrayElementType()->isArrayTy() ||
        *arrayIdx >= charsType->getArrayNumElements()) {
      return true;
    }
    charsType = charsType->getArrayElementType();
    chars += *arrayIdx * charsType->getArrayNumElements();
  } else if (!charsType->isArrayTy()) {
    return true;
  }
  __stride_rt_string_store(
      view, chars, static_cast<int32_t>(charsType->getArrayNumElements()));
  return true;
}

// Whether a value of type holds a String anywhere inside it
static bool holdsString(llvm::Type *type, llvm::Type *stringType) {
  if (type == stringType) {
    return true;
  }
  if (auto *array = llvm::dyn_cast<llvm::ArrayType>(type)) {
    return holdsString(array->getElementType(), stringType);
  }
  if (auto *structType = llvm::dyn_cast<llvm::StructType>(type)) {
    for (llvm::Type *element : structType->elements()) {
      if (holdsString(element, stringType)) {
        return true;
      }
    }
  }
  return false;
}

// Rebases the String pointers in the value of type at bytes that point into
// [from, from + size) onto [to, to + size)
static void relocateStrings(llvm::Type *type, llvm::Type *stringType,
                            const llvm::DataLayout &DL, char *bytes,
                            const char *from, size_t size, char *to) {
  if (!holdsString(type, stringType)) {
    return;
  }
  if (type == stringType) {
    const char *data = nullptr;
    std::memcpy(&data, bytes, sizeof(data));
    if (data >= from && data < from + size) {
      char *moved = to + (data - from);
      std::memcpy(bytes, &moved, sizeof(moved));
    }
    return;
  }
  if (auto *array = llvm::dyn_cast<llvm::ArrayType>(type)) {
    const uint64_t elementSize = DL.getTypeAllocSize(array->getElementType());
    for (uint64_t i = 0; i < array->getNumElements(); ++i) {
      relocateStrings(array->getElementType(), stringType, DL,
                      bytes + i * elementSize, from, size, to);
    }
    return;
  }
  if (auto *structType = llvm::dyn_cast<llvm::StructType>(type)) {
    const auto *layout = DL.getStructLayout(structType);
    for (unsigned i = 0; i < structType->getNumElements(); ++i) {
      relocateStrings(structType->getElementType(i), stringType, DL,
                      bytes + layout->getElementOffset(i), from, size, to);
    }
  }
}

void StrideEnvironment::relocateState(void *state, const void *from,
                                      const std::string &domain) const {
  if (!state || !from || state == from) {
    return;
  }
  const auto *info = mStrideEnv.getStateStructInfo(domain);
  const auto *DL = getDataLayout();
  auto stringIt = mStrideEnv.typesMap.find(DataTypes::String);
  if (!info || !info->structType || !DL ||
      stringIt == mStrideEnv.typesMap.end()) {
    return;
  }
  relocateStrings(info->structType, stringIt->second, *DL,
                  static_cast<char *>(state), static_cast<const char *>(from),
                  info->allocSize, static_cast<char *>(state));
}

void StrideEnvironment::copyState(void *destination, const void *source,
                                  const std::string &domain) const {
  if (!destination || !source || destination == source) {
    return;
  }
  const size_t size = getStateSize(domain);
  std::memcpy(destination, source, size);
  relocateState(destination, source, domain);
}

std::vector<StrideEnvironment::StatusEvent>
StrideEnvironment::getStatusLog(const void *statePtr, const std::string &domain,
                                uint32_t *total) const {
  std::vector<StatusEvent> events;
  if (total) {
    *total = 0;
  }
  const auto *info = mStrideEnv.getStateStructInfo(domain);
  const auto *DL = getDataLayout();
  if (!statePtr || !info || !info->structType || !DL) {
    return events;
  }
  auto logIt = info->varIndices.find(StrideCompiler::statusLogName(domain));
  auto countIt = info->varIndices.find(StrideCompiler::statusCountName(domain));
  if (logIt == info->varIndices.end() || countIt == info->varIndices.end() ||
      logIt->second >= info->fieldOffsets.size() ||
      countIt->second >= info->fieldOffsets.size()) {
    return events;
  }
  const auto *bytes = static_cast<const uint8_t *>(statePtr);
  uint32_t count = 0;
  std::memcpy(&count, bytes + info->fieldOffsets[countIt->second],
              sizeof(count));
  if (total) {
    *total = count;
  }
  auto *logType = llvm::dyn_cast<llvm::ArrayType>(
      info->structType->getElementType(logIt->second));
  if (!logType) {
    return events;
  }
  auto *entryType = llvm::cast<llvm::StructType>(logType->getElementType());
  const auto *entryLayout = DL->getStructLayout(entryType);
  const uint64_t entrySize = DL->getTypeAllocSize(entryType);
  const uint64_t size = logType->getNumElements();
  const uint64_t kept = std::min<uint64_t>(count, size);
  for (uint64_t i = count - kept; i < count; ++i) {
    const uint8_t *entry =
        bytes + info->fieldOffsets[logIt->second] + (i % size) * entrySize;
    StatusEvent event;
    std::memcpy(&event.line, entry + entryLayout->getElementOffset(0),
                sizeof(event.line));
    std::memcpy(&event.column, entry + entryLayout->getElementOffset(1),
                sizeof(event.column));
    std::memcpy(&event.code, entry + entryLayout->getElementOffset(2),
                sizeof(event.code));
    events.push_back(event);
  }
  return events;
}

static const StrideCompiler::StateStructInfo *
findStructInfo(const StrideCompiler &compilerState,
               const std::string &domainName) {
  if (domainName.empty()) {
    LOG_ERROR() << "findStructInfo called with empty domain name." << std::endl;
    return nullptr;
  }
  return compilerState.getStateStructInfo(domainName);
}

static std::optional<unsigned> findFieldByFunctionality(
    const StrideCompiler::StateStructInfo &info, StateMachineField field,
    const std::string &filter1 = "", const std::string &filter2 = "") {
  std::string suffix = StateMachine::getFieldSuffix(field);
  for (const auto &[key, idx] : info.varIndices) {
    if (key.length() >= suffix.length() &&
        key.compare(key.length() - suffix.length(), suffix.length(), suffix) ==
            0) {
      bool match1 = filter1.empty() || (key.find(filter1) != std::string::npos);
      bool match2 = filter2.empty() || (key.find(filter2) != std::string::npos);
      if (match1 && match2) {
        return idx;
      }
    }
  }
  return std::nullopt;
}

template <typename T>
std::optional<T>
StrideEnvironment::getStateVar(const void *statePtr, const std::string &varName,
                               std::optional<int> index,
                               const std::string &domainName) const {
  if (!statePtr)
    return std::nullopt;

  std::string baseName = varName;
  size_t arrayIdx = index.has_value() ? static_cast<size_t>(index.value()) : 0;

  const auto *info = findStructInfo(mStrideEnv, domainName);
  if (!info || !info->structType) {
    if (auto *ptr = const_cast<StrideEnvironment *>(this)->getGlobal<T>(varName)) {
      return *ptr;
    }
    return std::nullopt;
  }

  unsigned fieldIdx = 0;
  auto it = info->varIndices.find(baseName);
  if (it != info->varIndices.end()) {
    fieldIdx = it->second;
  } else {
    it = info->varIndices.find(varName);
    if (it != info->varIndices.end()) {
      fieldIdx = it->second;
    } else {
      bool found = false;
      for (const auto &[key, idx] : info->varIndices) {
        if (key.find(baseName) != std::string::npos) {
          fieldIdx = idx;
          found = true;
          break;
        }
      }
      if (!found) {
        if (auto *ptr = const_cast<StrideEnvironment *>(this)->getGlobal<T>(varName)) {
          return *ptr;
        }
        return std::nullopt;
      }
    }
  }

  if (fieldIdx >= info->fieldOffsets.size())
    return std::nullopt;

  uint64_t offset = info->fieldOffsets[fieldIdx];
  llvm::Type *fieldType = info->structType->getElementType(fieldIdx);

  const char *bytePtr = static_cast<const char *>(statePtr) + offset;
  if (fieldType->isArrayTy()) {
    llvm::Type *elemTy = fieldType->getArrayElementType();
    size_t elemSz = (fieldIdx < info->fieldAllocSizes.size() &&
                     fieldType->getArrayNumElements() > 0)
                        ? (info->fieldAllocSizes[fieldIdx] /
                           fieldType->getArrayNumElements())
                        : 0;
    if (elemSz == 0) {
      const auto *DL = getDataLayout();
      if (!DL)
        return std::nullopt;
      elemSz = DL->getTypeAllocSize(elemTy);
    }
    const char *elemPtr = bytePtr + (arrayIdx * elemSz);
    if constexpr (std::is_same_v<T, std::string>) {
      if (elemTy->isStructTy()) {
        const auto *view = reinterpret_cast<const StrideStringView *>(elemPtr);
        return view->toString();
      }
    } else if constexpr (std::is_same_v<T, StrideStringView>) {
      if (elemTy->isStructTy()) {
        return *reinterpret_cast<const StrideStringView *>(elemPtr);
      }
    } else {
      if (elemTy->isDoubleTy()) {
        return static_cast<T>(*reinterpret_cast<const double *>(elemPtr));
      } else if (elemTy->isFloatTy()) {
        return static_cast<T>(*reinterpret_cast<const float *>(elemPtr));
      } else if (elemTy->isIntegerTy(1) || elemTy->isIntegerTy(8)) {
        return static_cast<T>(*reinterpret_cast<const uint8_t *>(elemPtr));
      } else if (elemTy->isIntegerTy(16)) {
        return static_cast<T>(*reinterpret_cast<const int16_t *>(elemPtr));
      } else if (elemTy->isIntegerTy(32)) {
        return static_cast<T>(*reinterpret_cast<const int32_t *>(elemPtr));
      } else if (elemTy->isIntegerTy(64)) {
        return static_cast<T>(*reinterpret_cast<const int64_t *>(elemPtr));
      }
      return static_cast<T>(*reinterpret_cast<const int32_t *>(elemPtr));
    }
    return std::nullopt;
  }

  if constexpr (std::is_same_v<T, std::string>) {
    if (fieldType->isStructTy()) {
      const auto *view = reinterpret_cast<const StrideStringView *>(bytePtr);
      return view->toString();
    }
  } else if constexpr (std::is_same_v<T, StrideStringView>) {
    if (fieldType->isStructTy()) {
      return *reinterpret_cast<const StrideStringView *>(bytePtr);
    }
  } else {
    if (fieldType->isDoubleTy()) {
      return static_cast<T>(*reinterpret_cast<const double *>(bytePtr));
    } else if (fieldType->isFloatTy()) {
      return static_cast<T>(*reinterpret_cast<const float *>(bytePtr));
    } else if (fieldType->isIntegerTy(1) || fieldType->isIntegerTy(8)) {
      return static_cast<T>(*reinterpret_cast<const uint8_t *>(bytePtr));
    } else if (fieldType->isIntegerTy(16)) {
      return static_cast<T>(*reinterpret_cast<const int16_t *>(bytePtr));
    } else if (fieldType->isIntegerTy(32)) {
      return static_cast<T>(*reinterpret_cast<const int32_t *>(bytePtr));
    } else if (fieldType->isIntegerTy(64)) {
      return static_cast<T>(*reinterpret_cast<const int64_t *>(bytePtr));
    }
    return static_cast<T>(*reinterpret_cast<const int32_t *>(bytePtr));
  }
  return std::nullopt;
}

template <typename T>
bool StrideEnvironment::setStateVar(void *statePtr, const std::string &varName,
                                    T value, std::optional<int> index,
                                    const std::string &domainName) {
  if (!statePtr)
    return false;

  std::string baseName = varName;
  size_t arrayIdx = index.has_value() ? static_cast<size_t>(index.value()) : 0;
  auto bracketPos = varName.find('[');
  if (bracketPos != std::string::npos) {
    baseName = varName.substr(0, bracketPos);
    if (!index.has_value()) {
      auto closeBracketPos = varName.find(']', bracketPos);
      if (closeBracketPos != std::string::npos) {
        std::string idxStr =
            varName.substr(bracketPos + 1, closeBracketPos - bracketPos - 1);
        try {
          arrayIdx = std::stoul(idxStr);
        } catch (...) {
        }
      }
    }
  }

  const auto *info = findStructInfo(mStrideEnv, domainName);
  if (!info || !info->structType)
    return false;

  unsigned fieldIdx = 0;
  auto it = info->varIndices.find(baseName);
  if (it != info->varIndices.end()) {
    fieldIdx = it->second;
  } else {
    it = info->varIndices.find(varName);
    if (it != info->varIndices.end()) {
      fieldIdx = it->second;
    } else {
      bool found = false;
      for (const auto &[key, idx] : info->varIndices) {
        if (key.find(baseName) != std::string::npos) {
          fieldIdx = idx;
          found = true;
          break;
        }
      }
      if (!found)
        return false;
    }
  }

  if (fieldIdx >= info->fieldOffsets.size())
    return false;

  uint64_t offset = info->fieldOffsets[fieldIdx];
  llvm::Type *fieldType = info->structType->getElementType(fieldIdx);

  char *bytePtr = static_cast<char *>(statePtr) + offset;
  if (fieldType->isArrayTy()) {
    llvm::Type *elemTy = fieldType->getArrayElementType();
    size_t elemSz = (fieldIdx < info->fieldAllocSizes.size() &&
                     fieldType->getArrayNumElements() > 0)
                        ? (info->fieldAllocSizes[fieldIdx] /
                           fieldType->getArrayNumElements())
                        : 0;
    if (elemSz == 0) {
      const auto *DL = getDataLayout();
      if (!DL)
        return false;
      elemSz = DL->getTypeAllocSize(elemTy);
    }
    char *elemPtr = bytePtr + (arrayIdx * elemSz);
    if constexpr (std::is_same_v<T, std::string>) {
      if (elemTy->isStructTy()) {
        return storeStateString(
            *info, statePtr, baseName, elemPtr, arrayIdx,
            StrideStringView{value.c_str(), static_cast<int32_t>(value.size())});
      }
    } else if constexpr (std::is_same_v<T, StrideStringView>) {
      if (elemTy->isStructTy()) {
        return storeStateString(*info, statePtr, baseName, elemPtr, arrayIdx,
                                value);
      }
    } else {
      if (elemTy->isIntegerTy(1) || elemTy->isIntegerTy(8)) {
        *reinterpret_cast<int8_t *>(elemPtr) = static_cast<int8_t>(value);
      } else if (elemTy->isIntegerTy(32)) {
        *reinterpret_cast<int32_t *>(elemPtr) = value;
      } else if (elemTy->isIntegerTy(64)) {
        *reinterpret_cast<int64_t *>(elemPtr) = static_cast<int64_t>(value);
      } else if (elemTy->isDoubleTy()) {
        *reinterpret_cast<double *>(elemPtr) = static_cast<double>(value);
      } else if (elemTy->isFloatTy()) {
        *reinterpret_cast<float *>(elemPtr) = static_cast<float>(value);
      } else {
        *reinterpret_cast<int32_t *>(elemPtr) = value;
      }
      return true;
    }
    return false;
  }

  if constexpr (std::is_same_v<T, std::string>) {
    if (fieldType->isStructTy()) {
      return storeStateString(
          *info, statePtr, baseName, bytePtr, std::nullopt,
          StrideStringView{value.c_str(), static_cast<int32_t>(value.size())});
    }
  } else if constexpr (std::is_same_v<T, StrideStringView>) {
    if (fieldType->isStructTy()) {
      return storeStateString(*info, statePtr, baseName, bytePtr, std::nullopt,
                              value);
    }
  } else {
    if (fieldType->isIntegerTy(1) || fieldType->isIntegerTy(8)) {
      *reinterpret_cast<int8_t *>(bytePtr) = static_cast<int8_t>(value);
    } else if (fieldType->isIntegerTy(64)) {
      *reinterpret_cast<int64_t *>(bytePtr) = static_cast<int64_t>(value);
    } else if (fieldType->isDoubleTy()) {
      *reinterpret_cast<double *>(bytePtr) = static_cast<double>(value);
    } else if (fieldType->isFloatTy()) {
      *reinterpret_cast<float *>(bytePtr) = static_cast<float>(value);
    } else {
      *reinterpret_cast<int32_t *>(bytePtr) = value;
    }
    return true;
  }
  return false;
}

std::optional<size_t>
StrideEnvironment::stateMachineFieldOffset(StateMachineField field,
                                           const std::string &smName,
                                           const std::string &domainName) const {
  const auto *info = findStructInfo(mStrideEnv, domainName);
  if (!info || !info->structType) {
    return std::nullopt;
  }
  auto fieldIdxOpt = findFieldByFunctionality(*info, field, smName);
  if (!fieldIdxOpt || *fieldIdxOpt >= info->fieldOffsets.size()) {
    return std::nullopt;
  }
  return static_cast<size_t>(info->fieldOffsets[*fieldIdxOpt]);
}

std::optional<int32_t>
StrideEnvironment::getActiveStateId(const void *statePtr,
                                    const std::string &smName,
                                    const std::string &domainName) const {
  if (!statePtr) {
    return std::nullopt;
  }
  auto offset =
      stateMachineFieldOffset(StateMachineField::ActiveStateId, smName,
                              domainName);
  if (!offset) {
    return std::nullopt;
  }
  const char *bytePtr = static_cast<const char *>(statePtr) + *offset;
  return *reinterpret_cast<const int32_t *>(bytePtr);
}

std::optional<int32_t>
StrideEnvironment::getActiveStateId(const std::shared_ptr<void> &statePtr,
                                    const std::string &smName,
                                    const std::string &domainName) const {
  return getActiveStateId(statePtr.get(), smName, domainName);
}

bool StrideEnvironment::requestTransition(
    void *statePtr, int32_t transitionId, const std::string &smName,
    const std::string &domainName, std::optional<int32_t> transitionArg) {
  if (!statePtr) {
    return false;
  }
  auto offset = stateMachineFieldOffset(StateMachineField::TransitionRequestId,
                                        smName, domainName);
  if (!offset) {
    return false;
  }
  char *bytePtr = static_cast<char *>(statePtr) + *offset;
  *reinterpret_cast<int32_t *>(bytePtr) = transitionId;

  if (transitionArg.has_value()) {
    if (auto argOffset = stateMachineFieldOffset(
            StateMachineField::TransitionRequestArg, smName, domainName)) {
      char *argBytePtr = static_cast<char *>(statePtr) + *argOffset;
      *reinterpret_cast<int32_t *>(argBytePtr) = transitionArg.value();
    }
  }
  return true;
}

bool StrideEnvironment::requestTransition(
    const std::shared_ptr<void> &statePtr, int32_t transitionId,
    const std::string &smName, const std::string &domainName,
    std::optional<int32_t> transitionArg) {
  return requestTransition(statePtr.get(), transitionId, smName, domainName,
                           transitionArg);
}

std::optional<int32_t>
StrideEnvironment::getTransitionRequestId(const void *statePtr,
                                          const std::string &smName,
                                          const std::string &domainName) const {
  if (!statePtr)
    return std::nullopt;
  const auto *info = findStructInfo(mStrideEnv, domainName);
  if (!info || !info->structType)
    return std::nullopt;

  auto fieldIdxOpt = findFieldByFunctionality(
      *info, StateMachineField::TransitionRequestId, smName);
  if (!fieldIdxOpt || *fieldIdxOpt >= info->fieldOffsets.size())
    return std::nullopt;

  uint64_t offset = info->fieldOffsets[*fieldIdxOpt];
  const char *bytePtr = static_cast<const char *>(statePtr) + offset;
  return *reinterpret_cast<const int32_t *>(bytePtr);
}

std::optional<int32_t>
StrideEnvironment::getTransitionRequestId(const std::shared_ptr<void> &statePtr,
                                          const std::string &smName,
                                          const std::string &domainName) const {
  return getTransitionRequestId(statePtr.get(), smName, domainName);
}

std::optional<int32_t> StrideEnvironment::getHistoryStateId(
    const void *statePtr, const std::string &stateName,
    const std::string &smName, const std::string &domainName) const {
  if (!statePtr)
    return std::nullopt;
  const auto *info = findStructInfo(mStrideEnv, domainName);
  if (!info || !info->structType)
    return std::nullopt;

  auto fieldIdxOpt = findFieldByFunctionality(
      *info, StateMachineField::HistoryStateId, stateName, smName);
  if (!fieldIdxOpt || *fieldIdxOpt >= info->fieldOffsets.size())
    return std::nullopt;

  uint64_t offset = info->fieldOffsets[*fieldIdxOpt];
  const char *bytePtr = static_cast<const char *>(statePtr) + offset;
  return *reinterpret_cast<const int32_t *>(bytePtr);
}

std::optional<int32_t> StrideEnvironment::getHistoryStateId(
    const std::shared_ptr<void> &statePtr, const std::string &stateName,
    const std::string &smName, const std::string &domainName) const {
  return getHistoryStateId(statePtr.get(), stateName, smName, domainName);
}

std::optional<int32_t>
StrideEnvironment::getStateId(const std::string &stateName,
                              const std::string &smName,
                              const std::string &domainName) const {
  for (const auto &smInfo : mStrideEnv.stateMachineInfos) {
    if (!domainName.empty() && smInfo.domainName != domainName)
      continue;
    if (!smName.empty() && smInfo.smName != smName)
      continue;
    auto it = smInfo.stateIdsByName.find(stateName);
    if (it != smInfo.stateIdsByName.end()) {
      return it->second;
    }
  }
  return std::nullopt;
}

std::optional<int32_t> StrideEnvironment::getTransitionId(
    const std::string &transitionName, const std::string &smName,
    const std::string &domainName, const std::string &stateName) const {
  for (const auto &smInfo : mStrideEnv.stateMachineInfos) {
    if (!domainName.empty() && smInfo.domainName != domainName)
      continue;
    if (!smName.empty() && smInfo.smName != smName)
      continue;
    if (!stateName.empty()) {
      auto itState =
          smInfo.transitionIdsByStateAndName.find({stateName, transitionName});
      if (itState != smInfo.transitionIdsByStateAndName.end()) {
        return itState->second;
      }
    }
    auto it = smInfo.transitionIdsByName.find(transitionName);
    if (it != smInfo.transitionIdsByName.end()) {
      return it->second;
    }
  }
  return std::nullopt;
}

std::optional<int32_t> StrideEnvironment::getTransitionIdForState(
    const std::string &transitionName, const std::string &stateName,
    const std::string &smName, const std::string &domainName) const {
  return getTransitionId(transitionName, smName, domainName, stateName);
}

static void fillTypeInfo(llvm::Type *ty, const llvm::DataLayout *DL,
                         DataType &outType, std::string &outTypeName,
                         size_t &outElemSize) {
  if (!ty || !ty->isSized() || ty->isVoidTy()) {
    outType = DataType::CUSTOM;
    outTypeName = "";
    outElemSize = 0;
    return;
  }
  // The type name assumes signed integers. Callers that know the declaration
  // replace it with the declared data type.
  if (ty->isDoubleTy()) {
    outType = DataType::DOUBLE;
    outTypeName = "Float64";
    outElemSize = DL ? DL->getTypeAllocSize(ty) : 8;
  } else if (ty->isIntegerTy(32)) {
    outType = DataType::INT32;
    outTypeName = "Int32";
    outElemSize = DL ? DL->getTypeAllocSize(ty) : 4;
  } else if (ty->isIntegerTy(1)) {
    outType = DataType::BOOL;
    outTypeName = DataTypes::Switch;
    outElemSize = DL ? DL->getTypeAllocSize(ty) : 1;
  } else if (ty->isIntegerTy(64)) {
    outType = DataType::INT64;
    outTypeName = "Int64";
    outElemSize = DL ? DL->getTypeAllocSize(ty) : 8;
  } else if (ty->isIntegerTy(16)) {
    outType = DataType::INT16;
    outTypeName = "Int16";
    outElemSize = DL ? DL->getTypeAllocSize(ty) : 2;
  } else if (ty->isIntegerTy(8)) {
    outType = DataType::INT8;
    outTypeName = "Int8";
    outElemSize = DL ? DL->getTypeAllocSize(ty) : 1;
  } else if (ty->isFloatTy()) {
    outType = DataType::FLOAT32;
    outTypeName = "Float32";
    outElemSize = DL ? DL->getTypeAllocSize(ty) : 4;
  } else if (ty->isStructTy()) {
    auto *structTy = llvm::cast<llvm::StructType>(ty);
    if (structTy->isLiteral() && structTy->getNumElements() == 2 &&
        structTy->getElementType(0)->isPointerTy() &&
        structTy->getElementType(1)->isIntegerTy(32)) {
      outType = DataType::STRING;
      outTypeName = DataTypes::String;
      outElemSize = DL ? DL->getTypeAllocSize(ty) : sizeof(StrideStringView);
    } else {
      outType = DataType::STATE;
      outTypeName = structTy->hasName() ? structTy->getName().str() : "";
      outElemSize = DL ? DL->getTypeAllocSize(ty) : 0;
    }
  } else {
    outType = DataType::CUSTOM;
    outTypeName = "";
    outElemSize = DL ? DL->getTypeAllocSize(ty) : 0;
  }
}

std::vector<LangError> StrideEnvironment::getConversionWarnings() const {
  std::vector<LangError> warnings;
  for (const auto &tree : m_trees) {
    auto treeWarnings = CodeValidator::findLossyConversions(tree);
    warnings.insert(warnings.end(), treeWarnings.begin(), treeWarnings.end());
  }
  return warnings;
}

std::vector<FunctionArgInfo>
StrideEnvironment::getFunctionArgs(const std::string &funcName) const {
  std::vector<FunctionArgInfo> result;
  auto it = mStrideEnv.FunctionProtos.find(funcName);
  if (it == mStrideEnv.FunctionProtos.end()) {
    it = mStrideEnv.FunctionProtos.find(funcName + "_process");
  }
  if (it == mStrideEnv.FunctionProtos.end() && funcName.size() > 8 &&
      funcName.substr(funcName.size() - 8) == "_process") {
    it =
        mStrideEnv.FunctionProtos.find(funcName.substr(0, funcName.size() - 8));
  }
  if (it == mStrideEnv.FunctionProtos.end()) {
    return result;
  }
  const auto *DL = getDataLayout();
  const auto &proto = it->second;

  std::string baseDeclName = funcName;
  if (baseDeclName.size() > 8 &&
      baseDeclName.substr(baseDeclName.size() - 8) == "_process") {
    baseDeclName = baseDeclName.substr(0, baseDeclName.size() - 8);
  } else if (baseDeclName.size() > 5 &&
             baseDeclName.substr(baseDeclName.size() - 5) == "_init") {
    baseDeclName = baseDeclName.substr(0, baseDeclName.size() - 5);
  }

  std::shared_ptr<DeclarationNode> funcDecl;
  for (const auto &t : m_trees) {
    if (!t) {
      continue;
    }
    funcDecl = ASTQuery::findDeclarationByName(baseDeclName, {}, t);
    if (funcDecl) {
      break;
    }
  }
  if (!funcDecl && mStrideEnv.m_tree) {
    funcDecl =
        ASTQuery::findDeclarationByName(baseDeclName, {}, mStrideEnv.m_tree);
  }

  auto makeArgInfo = [&](const PrototypeArg &arg, FunctionArgInfo::Role role,
                         bool isPtr) {
    FunctionArgInfo info;
    info.name = arg.name;
    info.role = role;
    info.llvmType = arg.llvmType;
    info.isPointer = isPtr;
    // info.sizeProperty = prop.empty() ? arg.property : prop;

    fillTypeInfo(arg.llvmType, DL, info.type, info.typeName, info.elementSize);

    auto blocksVal = funcDecl ? funcDecl->getPropertyValue("entities") : nullptr;
    auto entityDecl =
        (funcDecl && blocksVal)
            ? ASTQuery::findDeclarationByName(
                  arg.name, {{funcDecl, blocksVal->getChildren()}}, nullptr)
            : nullptr;
    info.count = 1;
    if (entityDecl) {
      auto dataTypeName = StrideCompiler::getDataTypeName(entityDecl);
      if (!dataTypeName.empty()) {
        info.typeName = dataTypeName;
      }
      int sz =
          ASTQuery::getEntityDeclaredSize(entityDecl, {}, mStrideEnv.m_tree);
      if (sz > 0) {
        info.count = static_cast<size_t>(sz);
      } else {
        info.count = 0; // Undetermined dynamic size
        if (entityDecl->getNodeType() == AST::ArrayDeclaration) {
          // FIXME this should be calculated much earlier than here!
          auto arrayNode = entityDecl->getArrayIndex();
          if (arrayNode && arrayNode->index() &&
              !arrayNode->index()->getChildren().empty()) {
            auto firstIdx = arrayNode->index()->getChildren()[0];
            if (firstIdx->getNodeType() == AST::MemberAccess) {
              auto pp = std::static_pointer_cast<MemberAccessNode>(firstIdx);
              info.sizeProperty = pp->getEntity() + "_" + pp->getPropertyName();
            }
          }
        }
      }
    }
    info.totalBytes = info.elementSize * info.count;
    return info;
  };

  for (const auto &arg : proto->getOutArgs()) {
    result.push_back(makeArgInfo(arg, FunctionArgInfo::Role::Output, true));
  }
  for (const auto &arg : proto->getInArgs()) {
    result.push_back(makeArgInfo(arg, FunctionArgInfo::Role::Input, true));
  }
  for (const auto &arg : proto->getPropertyArgs()) {
    result.push_back(makeArgInfo(arg, FunctionArgInfo::Role::Property, true));
  }
  if (hasState(funcName) || hasState(baseDeclName)) {
    FunctionArgInfo info;
    info.name = "__state";
    info.role = FunctionArgInfo::Role::State;
    info.type = DataType::STATE;
    info.typeName = "struct." + baseDeclName + "_state";
    info.isPointer = true;
    info.count = 1;
    info.elementSize = getStateSize(baseDeclName);
    if (info.elementSize == 0) {
      info.elementSize = getStateSize(funcName);
    }
    info.totalBytes = info.elementSize;

    const auto *stateInfo = mStrideEnv.getStateStructInfo(baseDeclName);
    if (!stateInfo || !stateInfo->structType) {
      stateInfo = mStrideEnv.getStateStructInfo(funcName);
    }
    if (stateInfo && stateInfo->structType) {
      info.llvmType =
          llvm::PointerType::get(stateInfo->structType->getContext(), 0);
    } else if (mStrideEnv.TheContext) {
      info.llvmType = llvm::PointerType::get(*mStrideEnv.TheContext, 0);
    }
    result.push_back(info);
  }
  for (const auto &arg : proto->getExternalArgs()) {
    result.push_back(makeArgInfo(arg, FunctionArgInfo::Role::External, true));
  }
  for (const auto &arg : proto->getUsedMemberAccesses()) {
    result.push_back(
        makeArgInfo(arg, FunctionArgInfo::Role::MemberAccess, false));
  }
  return result;
}

size_t
StrideEnvironment::getFunctionArgCount(const std::string &funcName) const {
  return getFunctionArgs(funcName).size();
}

std::optional<FunctionArgInfo>
StrideEnvironment::getFunctionArg(const std::string &funcName,
                                  size_t index) const {
  auto args = getFunctionArgs(funcName);
  if (index < args.size()) {
    return args[index];
  }
  return std::nullopt;
}

std::optional<FunctionArgInfo>
StrideEnvironment::getFunctionArg(const std::string &funcName,
                                  const std::string &argName) const {
  for (const auto &arg : getFunctionArgs(funcName)) {
    if (arg.name == argName) {
      return arg;
    }
  }
  return std::nullopt;
}

int StrideEnvironment::getFunctionArgIndex(const std::string &funcName,
                                           const std::string &argName) const {
  auto args = getFunctionArgs(funcName);
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i].name == argName) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

InvokerParameterList::InvokerParameterList(std::vector<FunctionArgInfo> args)
    : m_args(args.size(), nullptr), m_argInfos(std::move(args)) {
  for (size_t i = 0; i < m_argInfos.size(); ++i) {
    m_nameToIndex[m_argInfos[i].name] = i;
  }
}

bool InvokerParameterList::setArg(size_t index, void *ptr) {
  if (index >= m_args.size()) {
    return false;
  }
  const auto &info = m_argInfos[index];
  if (!info.sizeProperty.empty() &&
      m_nameToIndex.find(info.sizeProperty) != m_nameToIndex.end()) {
    return false; // MUST use setArrayArg
  }
  m_args[index] = ptr;
  return true;
}

bool InvokerParameterList::setArg(const std::string &name, void *ptr) {
  auto it = m_nameToIndex.find(name);
  if (it == m_nameToIndex.end()) {
    return false;
  }
  return setArg(it->second, ptr);
}

bool InvokerParameterList::setState(void *statePtr) {
  for (size_t i = 0; i < m_argInfos.size(); ++i) {
    if (m_argInfos[i].role == FunctionArgInfo::Role::State) {
      m_args[i] = statePtr;
      return true;
    }
  }
  return setArg("__state", statePtr);
}

bool InvokerParameterList::setProperty(const std::string &name, int32_t value) {
  auto it = m_nameToIndex.find(name);
  if (it == m_nameToIndex.end()) {
    return false;
  }
  // Store the value locally inside the FunctionArgInfo struct so its address is
  // stable
  m_argInfos[it->second].propertyValue = value;
  m_args[it->second] = &m_argInfos[it->second].propertyValue;
  return true;
}

bool InvokerParameterList::setArrayArg(const std::string &name, void *ptr,
                                       size_t size) {
  auto it = m_nameToIndex.find(name);
  if (it == m_nameToIndex.end()) {
    return false;
  }
  m_args[it->second] = ptr; // Bypass setArg validation

  const auto &propName = m_argInfos[it->second].sizeProperty;
  if (!propName.empty()) {
    return setProperty(propName, static_cast<int32_t>(size));
  }
  return true;
}

void *InvokerParameterList::getArg(size_t index) const {
  if (index < m_args.size()) {
    return m_args[index];
  }
  return nullptr;
}

void *InvokerParameterList::getArg(const std::string &name) const {
  auto it = m_nameToIndex.find(name);
  if (it != m_nameToIndex.end()) {
    return m_args[it->second];
  }
  return nullptr;
}

bool InvokerParameterList::isComplete() const {
  if (m_args.empty() && !m_argInfos.empty()) {
    return false;
  }
  for (void *ptr : m_args) {
    if (!ptr) {
      return false;
    }
  }
  return true;
}

const FunctionArgInfo *InvokerParameterList::getArgInfo(size_t index) const {
  if (index < m_argInfos.size()) {
    return &m_argInfos[index];
  }
  return nullptr;
}

const FunctionArgInfo *
InvokerParameterList::getArgInfo(const std::string &name) const {
  auto it = m_nameToIndex.find(name);
  if (it != m_nameToIndex.end()) {
    return &m_argInfos[it->second];
  }
  return nullptr;
}

InvokerParameterList
StrideEnvironment::createInvokerParamList(const std::string &funcName) const {
  return InvokerParameterList(getFunctionArgs(funcName));
}

int32_t StrideEnvironment::invoke(const std::string &funcName, void **args) {
  auto sym = getFunction(funcName + "_invoker");
  if (!sym) {
    auto err = sym.takeError();
    LOG_ERROR() << "Invoker for function not found: " << funcName + "_invoker"
                << ". Error: " << llvm::toString(std::move(err)) << std::endl;
    return -1;
  }
  auto *invoker = sym->toPtr<int32_t (*)(void **)>();
  return invoker(args);
}

int32_t StrideEnvironment::invoke(const std::string &funcName,
                                  InvokerParameterList &params) {
  return invoke(funcName, params.data());
}

bool StrideEnvironment::isDirectApiCallable(const std::string &funcName,
                                            std::string *reason) const {
  std::string baseName = funcName;
  const std::string invSuffix = "_invoker";
  if (baseName.size() > invSuffix.size() &&
      baseName.compare(baseName.size() - invSuffix.size(), invSuffix.size(),
                       invSuffix) == 0) {
    baseName.erase(baseName.size() - invSuffix.size());
  }

  // Domain lifecycle/process functions are always valid API entry points.
  for (const char *domSuffix : {"_process", "_init", "_reset", "_load"}) {
    std::string suf(domSuffix);
    if (baseName.size() > suf.size() &&
        baseName.compare(baseName.size() - suf.size(), suf.size(), suf) == 0) {
      std::string domPrefix = baseName.substr(0, baseName.size() - suf.size());
      for (const auto &t : m_trees) {
        if (t && ASTQuery::findDomainDeclaration(domPrefix, t)) {
          return true;
        }
      }
      if (mStrideEnv.m_tree &&
          ASTQuery::findDomainDeclaration(domPrefix, mStrideEnv.m_tree)) {
        return true;
      }
    }
  }

  std::vector<std::string> candidates{baseName};
  if (auto mangled = mStrideEnv.mangler.resolveUnique(baseName)) {
    candidates.push_back(*mangled);
  }

  for (const auto &cand : candidates) {
    auto planIt = mStrideEnv.moduleSlicePlans.find(cand);
    if (planIt != mStrideEnv.moduleSlicePlans.end() &&
        planIt->second.isMultidomain) {
      if (reason) {
        *reason = "Function '" + baseName +
                  "' is a multidomain module and cannot be called directly "
                  "through the API; call it through a domain instead.";
      }
      return false;
    }
    for (const auto &[modName, plan] : mStrideEnv.moduleSlicePlans) {
      if (!plan.isMultidomain) {
        continue;
      }
      for (const auto &slice : plan.slices) {
        if (slice.llvmFuncName == cand) {
          if (reason) {
            *reason = "Function '" + baseName +
                      "' is a multidomain module slice and cannot be called "
                      "directly through the API; call it through a domain instead.";
          }
          return false;
        }
      }
    }
    auto fixed = mStrideEnv.modulesWithFixedDomainEntities.find(cand);
    if (fixed != mStrideEnv.modulesWithFixedDomainEntities.end()) {
      if (reason) {
        *reason = "Function '" + baseName + "' has entities in domain '" +
                  fixed->second +
                  "' and cannot be called directly through the API; call it "
                  "through a domain instead.";
      }
      return false;
    }
  }
  return true;
}

int32_t StrideEnvironment::stepTick(const std::string &domainOrFuncName,
                                   void *statePtr,
                                   const std::vector<void *> &inOutArgs) {
  // A domain name runs its process function, <domain>_process
  std::string targetFunc = domainOrFuncName;
  if (mStrideEnv.FunctionProtos.find(targetFunc) ==
      mStrideEnv.FunctionProtos.end()) {
    for (const auto &suffix : {"_process", "::process"}) {
      if (mStrideEnv.FunctionProtos.find(targetFunc + suffix) !=
          mStrideEnv.FunctionProtos.end()) {
        targetFunc = targetFunc + suffix;
        break;
      }
    }
  }

  std::string apiErr;
  if (!isDirectApiCallable(targetFunc, &apiErr)) {
    LOG_ERROR() << apiErr << std::endl;
    return -1;
  }

  auto argInfos = getFunctionArgs(targetFunc);
  std::vector<void *> callArgs(argInfos.size(), nullptr);
  size_t userArgIdx = 0;

  for (size_t i = 0; i < argInfos.size(); ++i) {
    if (argInfos[i].role == FunctionArgInfo::Role::State) {
      callArgs[i] = statePtr ? statePtr : allocateState(targetFunc);
    } else if (userArgIdx < inOutArgs.size()) {
      callArgs[i] = inOutArgs[userArgIdx++];
    }
  }

  return invoke(targetFunc, callArgs.data());
}

std::string StrideEnvironment::getPreparedAstCacheTag() const {
  std::string tag = "prepared_JIT";
  // A tree prepared without validation must not let a validating build
  // skip it
  if (m_validate) {
    tag += "_validated";
  }
  if (!m_systemOverride.empty()) {
    tag += "_sys_" + m_systemOverride;
  }
  if (!m_boardOverride.empty()) {
    tag += "_board_" + m_boardOverride;
  }
  if (!m_targetTriple.empty()) {
    tag += "_target_" + m_targetTriple;
    if (!m_targetCPU.empty()) {
      tag += "_" + m_targetCPU;
    }
  }
  return tag;
}

std::string StrideEnvironment::getJitObjectTag() const {
  std::string triple = m_targetTriple.empty()
                           ? llvm::sys::getDefaultTargetTriple()
                           : m_targetTriple;
  std::string tag = "jit_obj_" + triple + "_" + (m_optimizeCode ? "O2" : "O0") +
                    (mStrideEnv.boundsCheck ? "_bounds" : "_nobounds");
  if (!m_systemOverride.empty()) {
    tag += "_sys_" + m_systemOverride;
  }
  if (!m_boardOverride.empty()) {
    tag += "_board_" + m_boardOverride;
  }
  return tag;
}

std::string HostFunctionSignature::toString() const {
  std::string text = typeName(result);
  text += "(";
  for (size_t i = 0; i < params.size(); ++i) {
    text += (i ? ", " : "") + std::string(typeName(params[i]));
  }
  return text + ")";
}

const char *HostFunctionSignature::typeName(Type type) {
  switch (type) {
  case Type::Void:
    return "void";
  case Type::Bool:
    return "bool";
  case Type::I8:
    return "int8_t";
  case Type::I16:
    return "int16_t";
  case Type::I32:
    return "int32_t";
  case Type::I64:
    return "int64_t";
  case Type::Float:
    return "float";
  case Type::Double:
    return "double";
  case Type::Pointer:
    return "void *";
  case Type::Unchecked:
    return "(struct)";
  }
  return "?";
}

namespace {

bool matchesHostType(llvm::Type *type, HostFunctionSignature::Type host) {
  using T = HostFunctionSignature::Type;
  switch (host) {
  case T::Void:
    return type->isVoidTy();
  case T::Bool:
    return type->isIntegerTy(1);
  case T::I8:
    return type->isIntegerTy(8);
  case T::I16:
    return type->isIntegerTy(16);
  case T::I32:
    return type->isIntegerTy(32);
  case T::I64:
    return type->isIntegerTy(64);
  case T::Float:
    return type->isFloatTy();
  case T::Double:
    return type->isDoubleTy();
  case T::Pointer:
    return type->isPointerTy();
  case T::Unchecked:
    return true;
  }
  return false;
}

// An LLVM type as the C type it stands for, for messages
std::string cTypeName(llvm::Type *type) {
  if (type->isVoidTy()) {
    return "void";
  }
  if (type->isIntegerTy(1)) {
    return "bool";
  }
  if (type->isIntegerTy()) {
    return "int" + std::to_string(type->getIntegerBitWidth()) + "_t";
  }
  if (type->isFloatTy()) {
    return "float";
  }
  if (type->isDoubleTy()) {
    return "double";
  }
  if (type->isPointerTy()) {
    return "void *";
  }
  return "(struct)";
}

std::string cSignature(llvm::FunctionType *type) {
  std::string text = cTypeName(type->getReturnType()) + "(";
  for (unsigned i = 0; i < type->getNumParams(); ++i) {
    text += (i ? ", " : "") + cTypeName(type->getParamType(i));
  }
  return text + ")";
}

// The platformModule whose processing calls the symbol, to point at it
std::shared_ptr<DeclarationNode>
findPlatformModuleCalling(const std::vector<ASTNode> &trees,
                          const std::string &symbol) {
  for (const auto &tree : trees) {
    if (!tree) {
      continue;
    }
    for (const auto &child : tree->getChildren()) {
      if (!child || child->getNodeType() != AST::Declaration) {
        continue;
      }
      auto decl = std::static_pointer_cast<DeclarationNode>(child);
      if (decl->getEntityType() != "platformModule" &&
          decl->getEntityType() != "platformEntity") {
        continue;
      }
      auto processing = ASTQuery::stringProperty(decl, "processing");
      auto at = processing.find("@" + symbol);
      if (at == std::string::npos) {
        continue;
      }
      auto after = at + 1 + symbol.size();
      if (after == processing.size() ||
          !(std::isalnum(static_cast<unsigned char>(processing[after])) ||
            processing[after] == '_')) {
        return decl;
      }
    }
  }
  return nullptr;
}

// The C library functions generated code calls without a platformModule
// naming them (memory intrinsics, libm calls LLVM lowers to, the stack probe
// and 128-bit division helpers): the only process symbols an untrusted
// program links besides the registered host functions
bool isRuntimeSymbol(const std::string &name) {
  static const std::set<std::string> runtime = {
      "memcpy", "memmove", "memset", "memcmp", "__chkstk", "___chkstk_ms",
      "__chkstk_darwin", "_fltused", "__security_cookie",
      "__security_check_cookie", "__stack_chk_fail", "__stack_chk_guard",
      "__divti3", "__udivti3", "__modti3", "__umodti3", "__muloti4",
      "floor", "floorf", "ceil", "ceilf", "trunc", "truncf", "round",
      "roundf", "rint", "rintf", "nearbyint", "nearbyintf", "fabs", "fabsf",
      "fmod", "fmodf", "fmin", "fminf", "fmax", "fmaxf", "sqrt", "sqrtf",
      "pow", "powf", "exp", "expf", "exp2", "exp2f", "log", "logf", "log2",
      "log2f", "log10", "log10f", "sin", "sinf", "cos", "cosf", "tan",
      "tanf", "asin", "asinf", "acos", "acosf", "atan", "atanf", "atan2",
      "atan2f", "sinh", "sinhf", "cosh", "coshf", "tanh", "tanhf", "copysign",
      "copysignf", "ldexp", "ldexpf", "frexp", "frexpf"};
  return runtime.count(name) > 0;
}

} // namespace

void StrideEnvironment::registerBuiltinHostFunctions() {
  registerHostFunction("sin", static_cast<double (*)(double)>(&std::sin));
  registerHostFunction("cos", static_cast<double (*)(double)>(&std::cos));
  registerHostFunction("tan", static_cast<double (*)(double)>(&std::tan));
  registerHostFunction("__stride_Greater_d_dd", &__stride_Greater_d_dd);
  registerHostFunction("__stride_rt_random_int", &__stride_rt_random_int);
  registerHostFunction("__stride_rt_sleep", &__stride_rt_sleep);
  registerHostFunction("__stride_rt_sleep_tick_ready", &__stride_rt_sleep_tick_ready);
  registerHostFunction("__stride_rt_gpio_write", &__stride_rt_gpio_write);
  registerHostFunction("__stride_rt_gpio_read", &__stride_rt_gpio_read);
  registerHostFunction("__stride_rt_gpio_modify", &__stride_rt_gpio_modify);
  registerHostFunction("__stride_rt_string_store", &__stride_rt_string_store);
  registerHostFunction("__stride_rt_string_substring", &__stride_rt_string_substring);
  registerHostFunction("__stride_rt_string_trim", &__stride_rt_string_trim);
  registerHostFunction("__stride_rt_string_trim_left", &__stride_rt_string_trim_left);
  registerHostFunction("__stride_rt_string_trim_right", &__stride_rt_string_trim_right);
  registerHostFunction("__stride_rt_string_find", &__stride_rt_string_find);
  registerHostFunction("__stride_rt_string_find_last", &__stride_rt_string_find_last);
  registerHostFunction("__stride_rt_string_contains", &__stride_rt_string_contains);
  registerHostFunction("__stride_rt_string_starts_with", &__stride_rt_string_starts_with);
  registerHostFunction("__stride_rt_string_ends_with", &__stride_rt_string_ends_with);
  registerHostFunction("__stride_rt_string_equal", &__stride_rt_string_equal);
  registerHostFunction("__stride_rt_string_compare", &__stride_rt_string_compare);
  registerHostFunction("__stride_rt_string_length", &__stride_rt_string_length);
  registerHostFunction("__stride_rt_string_is_empty", &__stride_rt_string_is_empty);
  registerHostFunction("__stride_rt_string_parse_int", &__stride_rt_string_parse_int);
  registerHostFunction("__stride_rt_string_parse_real", &__stride_rt_string_parse_real);
  registerHostFunction("__stride_rt_string_println", &__stride_rt_string_println);
  registerHostFunction("__stride_rt_string_print", &__stride_rt_string_print);
  registerHostFunction("__stride_rt_string_tokenize", &__stride_rt_string_tokenize);
  registerHostFunction("__stride_rt_string_concat_n", &__stride_rt_string_concat_n);
  registerHostFunction("__stride_rt_string_format", &__stride_rt_string_format);
  registerHostFunction("__stride_rt_string_repeat", &__stride_rt_string_repeat);
  registerHostFunction("__stride_rt_string_token_at", &__stride_rt_string_token_at);
  registerHostFunction("__stride_rt_string_token_count", &__stride_rt_string_token_count);
}

bool StrideEnvironment::checkHostFunctions(const llvm::Module &module) {
  m_uncheckedHostFunctions.clear();
  bool ok = true;
  for (const auto &function : module.functions()) {
    if (!function.isDeclaration() || function.isIntrinsic()) {
      continue;
    }
    std::string name = function.getName().str();
    auto registered = m_hostFunctions.find(name);
    if (registered == m_hostFunctions.end()) {
      m_uncheckedHostFunctions.push_back(name);
      continue;
    }
    const auto &host = registered->second.signature;
    auto *type = function.getFunctionType();
    bool same = !type->isVarArg() && type->getNumParams() == host.params.size() &&
                matchesHostType(type->getReturnType(), host.result);
    for (unsigned i = 0; same && i < type->getNumParams(); ++i) {
      same = matchesHostType(type->getParamType(i), host.params[i]);
    }
    if (same) {
      continue;
    }
    ok = false;
    std::string where;
    if (auto decl = findPlatformModuleCalling(m_trees, name)) {
      where = decl->getFilename() + ":" + std::to_string(decl->getLine()) +
              ": platformModule " + decl->getName() + " ";
    }
    LOG_ERROR() << where << "calls " << name << " as "
                << cSignature(type) << ", but the host function is "
                << host.toString()
                << ". Make the platformModule's inputs and outputs match the "
                   "C function."
                << std::endl;
  }
  if (m_hostFunctionsOnly) {
    for (const auto &name : m_uncheckedHostFunctions) {
      if (isRuntimeSymbol(name)) {
        continue;
      }
      ok = false;
      std::string where;
      if (auto decl = findPlatformModuleCalling(m_trees, name)) {
        where = decl->getFilename() + ":" + std::to_string(decl->getLine()) +
                ": platformModule " + decl->getName() + " ";
      }
      LOG_ERROR() << where << "calls " << name
                  << ", which is not a host function: this program may "
                     "only call registered host functions"
                  << std::endl;
    }
  }
  return ok;
}

std::string StrideEnvironment::platformPrototypes() const {
  if (!mStrideEnv.TheModule) {
    return {};
  }
  std::string text;
  for (const auto &function : mStrideEnv.TheModule->functions()) {
    if (!function.isDeclaration()) {
      continue;
    }
    auto prototypes = mStrideEnv.cPrototypes.find(function.getName().str());
    if (prototypes != mStrideEnv.cPrototypes.end()) {
      for (const auto &prototype : prototypes->second) {
        text += prototype + "\n";
      }
    }
  }
  if (text.empty()) {
    return {};
  }
  // No system header: this is included before everything else, and would
  // set the C library's feature macros before the file's own. The types are
  // the compiler's names for them (__UINT32_TYPE__ is uint32_t), and the
  // target String runtime's struct tags (strideruntime_string.c).
  return "\n/* The platform functions this program calls, as its\n"
         "   platformModules declare them (generated by stride). A\n"
         "   'conflicting types' error for one of them means a\n"
         "   platformModule's inputs or outputs don't match the C function\n"
         "   (or two platformModules disagree). */\n"
         "struct StrideString;\n"
         "struct StrideFormatArg;\n"
         "#define STRIDE_C_STRING struct StrideString\n"
         "#define STRIDE_C_FORMAT_ARG struct StrideFormatArg\n"
         "#ifdef __cplusplus\n"
         "#define STRIDE_C_BOOL bool\n"
         "extern \"C\" {\n"
         "#else\n"
         "#define STRIDE_C_BOOL _Bool\n"
         "#endif\n" +
         text + "#ifdef __cplusplus\n}\n#endif\n";
}

bool StrideEnvironment::compileInMemory() {
  snapshotStateDefaults();
  std::vector<uint8_t> cachedObjBytes;
  std::string objTag = getJitObjectTag();
  std::vector<std::filesystem::path> deps;
  for (const auto &p : m_includePaths) {
    deps.emplace_back(p);
  }

  bool haveCachedObj = false;
  if (m_cacheObjectCode && !m_primarySourcePath.empty() &&
      CacheManager::instance().isEnabled()) {
    haveCachedObj = CacheManager::instance().loadCachedBinary(
        m_primarySourcePath, cachedObjBytes, deps, objTag, ".obj");
  }

  if (!haveCachedObj) {
    mStrideEnv.finalizeDebugInfo();
    if (m_optimizeCode && !m_moduleOptimized && m_optimizationLevel > 0) {
      optimizeModule();
    }
    if (m_cacheBitcode && !m_primarySourcePath.empty() &&
        CacheManager::instance().isEnabled() && mStrideEnv.TheModule) {
      std::string bcBuf;
      llvm::raw_string_ostream bcStream(bcBuf);
      llvm::WriteBitcodeToFile(*mStrideEnv.TheModule, bcStream);
      CacheManager::instance().saveCachedBinary(
          m_primarySourcePath, bcBuf.data(), bcBuf.size(), deps, objTag, ".bc");
    }
  }

  initializeJIT();

  auto JTMB = llvm::orc::JITTargetMachineBuilder::detectHost();
  if (!JTMB) {
    LOG_ERROR() << "Can't detect the host machine for the JIT: "
                << llvm::toString(JTMB.takeError()) << std::endl;
    return false;
  }
  // JTMB->setCodeModel(llvm::CodeModel::Small);

  auto JIT_ =
      llvm::orc::LLJITBuilder()
          .setJITTargetMachineBuilder(std::move(*JTMB))
          //          .setObjectLinkingLayerCreator(
          //              [&](orc::ExecutionSession &ES, const Triple &TT) {
          //                  // Create ObjectLinkingLayer.
          //                  auto ObjLinkingLayer =
          //                  std::make_unique<orc::ObjectLinkingLayer>(
          //                      ES,
          // jitlink::InProcessMemoryManager::Create());
          //                  // Add an instance of our plugin.
          //// ObjLinkingLayer->addPlugin(std::make_unique<MyPlugin>());
          //                  return ObjLinkingLayer;
          //              })
          .create();
  if (!JIT_) {
    LOG_ERROR() << "JIT could not be created. Have you called initializeJIT()?"
                << std::endl;
    return false; // JIT.takeError();
  }
  JIT = std::move(*JIT_);
  if (m_debugInfo) {
    if (auto *rtld = llvm::dyn_cast<llvm::orc::RTDyldObjectLinkingLayer>(
            &JIT->getObjLinkingLayer())) {
      if (auto *gdbListener =
              llvm::JITEventListener::createGDBRegistrationListener()) {
        rtld->registerJITEventListener(*gdbListener);
      }
    }
  }
  // An untrusted program finds only the C runtime functions generated code
  // calls in the process; registered host functions are defined below
  llvm::orc::DynamicLibrarySearchGenerator::SymbolPredicate processSymbols;
  if (m_hostFunctionsOnly) {
    const char prefix = JIT->getDataLayout().getGlobalPrefix();
    processSymbols = [prefix](const llvm::orc::SymbolStringPtr &symbol) {
      std::string name((*symbol).begin(), (*symbol).end());
      if (prefix != '\0' && !name.empty() && name[0] == prefix) {
        name = name.substr(1);
      }
      if (isRuntimeSymbol(name)) {
        return true;
      }
      LOG_ERROR() << "Not linking " << name
                  << ": this program may only call registered host functions"
                  << std::endl;
      return false;
    };
  }
  auto librarySearch =
      llvm::orc::DynamicLibrarySearchGenerator::GetForCurrentProcess(
          JIT->getDataLayout().getGlobalPrefix(), processSymbols);
  if (!librarySearch) {
    return false;
  }
  JIT->getMainJITDylib().addGenerator(std::move(*librarySearch));
  // TODO only load required libraries
  std::string err;
#ifndef _WIN32
  if (!loadLibrary("m", err)) {
    LOG_ERROR() << "Failed to load m: " << err << std::endl;
  }
#endif
  // if (!loadLibrary("StrideLib", err)) {
  //   LOG_ERROR() << "Failed to load StrideLib: " << err << std::endl;
  // }
  if (llvm::sys::DynamicLibrary::LoadLibraryPermanently(nullptr, &err)) {
    LOG_ERROR() << "Failed to load current symbols: " << err << std::endl;
  }
  JIT->getMainJITDylib().addGenerator(llvm::cantFail(
      llvm::orc::DynamicLibrarySearchGenerator::GetForCurrentProcess(
          JIT->getDataLayout().getGlobalPrefix(), processSymbols)));

  // Load any active native components into their isolated per-component JITDylibs.
  if (!m_activeComponents.empty()) {
    std::string hostTriple = llvm::sys::getDefaultTargetTriple();
    for (const auto &comp : m_activeComponents) {
      if (!comp.native) {
        continue;
      }
      std::string matchedJitPath;
      for (const auto &nt : comp.nativeTargets) {
        if (!nt.jitPath.empty() &&
            (nt.triple == hostTriple ||
             hostTriple.rfind(nt.triple, 0) == 0 ||
             nt.triple.rfind(hostTriple, 0) == 0)) {
          matchedJitPath =
              (std::filesystem::path(comp.rootDir) / nt.jitPath).generic_string();
          break;
        }
      }
      if (!matchedJitPath.empty()) {
        std::vector<std::string> allowedSyms;
        if (auto it = m_componentSymbols.find(comp.name);
            it != m_componentSymbols.end()) {
          allowedSyms = it->second;
        }
        std::string loadErr;
        if (!loadComponentLibrary(comp.name, matchedJitPath, allowedSyms,
                                  loadErr)) {
          LOG_ERROR() << loadErr << std::endl;
          return false;
        }
      }
    }
  }
  registerBuiltinHostFunctions();
  if (mStrideEnv.TheModule && !checkHostFunctions(*mStrideEnv.TheModule)) {
    return false;
  }
  llvm::orc::SymbolMap M;
  llvm::orc::MangleAndInterner Mangle(JIT->getExecutionSession(),
                                      JIT->getDataLayout());
  for (const auto &[name, function] : m_hostFunctions) {
#if LLVM_VERSION_MAJOR >= 15
    M[Mangle(name)] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(function.address),
        llvm::JITSymbolFlags::Exported);
#else
    M[Mangle(name)] = llvm::JITEvaluatedSymbol(
        llvm::pointerToJITTargetAddress(function.address),
        llvm::JITSymbolFlags::Exported);
#endif
  }
  llvm::cantFail(JIT->getMainJITDylib().define(llvm::orc::absoluteSymbols(M)));

  m_dataLayout = JIT->getDataLayout();

  if (haveCachedObj && !cachedObjBytes.empty()) {
    auto memBuf = llvm::MemoryBuffer::getMemBufferCopy(
        llvm::StringRef(reinterpret_cast<const char *>(cachedObjBytes.data()),
                        cachedObjBytes.size()));
    if (auto Err = JIT->addObjectFile(std::move(memBuf))) {
      LOG_ERROR() << "Failed to add cached object file to JIT: "
                  << llvm::toString(std::move(Err)) << std::endl;
    } else {
      return true;
    }
  }

  if (m_cacheObjectCode && !m_primarySourcePath.empty() &&
      CacheManager::instance().isEnabled() && mStrideEnv.TheModule) {
    if (auto hostJTMB = llvm::orc::JITTargetMachineBuilder::detectHost()) {
      if (auto TM = hostJTMB->createTargetMachine()) {
        llvm::legacy::PassManager pass;
        llvm::SmallVector<char, 0> objBuf;
        llvm::raw_svector_ostream dest(objBuf);
#if LLVM_VERSION_MAJOR >= 18
        if (!(*TM)->addPassesToEmitFile(pass, dest, nullptr,
                                        llvm::CodeGenFileType::ObjectFile)) {
#else
        if (!(*TM)->addPassesToEmitFile(pass, dest, nullptr,
                                        llvm::CGFT_ObjectFile)) {
#endif
          pass.run(*mStrideEnv.TheModule);
          CacheManager::instance().saveCachedBinary(
              m_primarySourcePath, objBuf.data(), objBuf.size(), deps, objTag,
              ".obj");
          auto memBuf = llvm::MemoryBuffer::getMemBufferCopy(
              llvm::StringRef(objBuf.data(), objBuf.size()));
          if (auto Err = JIT->addObjectFile(std::move(memBuf))) {
            LOG_ERROR() << "Failed to add compiled object file to JIT: "
                        << llvm::toString(std::move(Err)) << std::endl;
            return false;
          }
          return true;
        }
      }
    }
  }

  mStrideEnv.finalizeDebugInfo();

  if (mStrideEnv.TheModule && mStrideEnv.TheContext) {
    snapshotStateDefaults();
    TSCtx = llvm::orc::ThreadSafeContext(std::move(mStrideEnv.TheContext));
    if (auto Err = JIT->addIRModule(llvm::orc::ThreadSafeModule(
            std::move(mStrideEnv.TheModule), TSCtx))) {
      return false;
    }
    // The JIT owns (and will destroy) the module and its globals now; any
    // constant referencing them may dangle. Runtime code uses defaultBytes.
    for (auto &[instance, info] : mStrideEnv.stateStructMap) {
      info.defaultConstant = nullptr;
    }
  }
  return true;
}



bool StrideEnvironment::compileObjectToDisk(std::string path) {
  if (m_optimizeCode && !m_moduleOptimized) {
    optimizeModule();
  }
  auto fspath = std::filesystem::path(path);
  if (!std::filesystem::exists(fspath)) {
    std::filesystem::create_directories(fspath);
  }
  { // Write header file
    auto headerFile = fspath.append("stride_include.h");
    std::ofstream f(headerFile.string());
    if (!f.good()) {
      LOG_ERROR() << "Could not create header " << headerFile.string()
                  << std::endl;
      return false;
    }
    f << "// Auto generated by stridejit. Do not modify" << std::endl;
    f << "#pragma once" << std::endl << std::endl;
    for (const auto &domain : mStrideEnv.domainArgs) {
      f << "int"; // Return type
      f << " " << domain.first << "_process(";
      for (const auto &domainFunc : domain.second) {
        if (&domainFunc != &domain.second.front()) {
          f << ", ";
        }
        if (domainFunc.type == DataType::DOUBLE) {
          f << "double *";
        } else if (domainFunc.type == DataType::INT32) {
          f << "int *";
        } else if (domainFunc.type == DataType::BOOL) {
          f << "bool *";
        } else if (domainFunc.type == DataType::STRING) {
          f << "StrideStringView *";
        } else if (domainFunc.type == DataType::FLOAT32) {
          f << "float *";
        } else if (domainFunc.type == DataType::INT8) {
          f << "int8_t *";
        } else if (domainFunc.type == DataType::INT16) {
          f << "int16_t *";
        } else if (domainFunc.type == DataType::INT64) {
          f << "int64_t *";
        } else {
          f << "void *";
        }
        f << " " << domainFunc.name;
      }
      f << ");" << std::endl << std::endl;
    }
  }

  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargets();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmPrinters();

  // LLVMInitializeAArch64TargetInfo();
  // LLVMInitializeX86TargetInfo();
  // LLVMInitializeARMTargetInfo();
  // LLVMInitializeWebAssemblyTargetInfo();

  // LLVMInitializeAArch64Target();
  // LLVMInitializeX86Target();
  // LLVMInitializeARMTarget();
  // LLVMInitializeWebAssemblyTarget();

  // LLVMInitializeAArch64TargetMC();
  // LLVMInitializeX86TargetMC();
  // LLVMInitializeARMTargetMC();
  // LLVMInitializeWebAssemblyTargetMC();

  // LLVMInitializeAArch64AsmParser();
  // LLVMInitializeX86AsmParser();
  // LLVMInitializeARMAsmParser();
  // LLVMInitializeWebAssemblyAsmParser();

  // LLVMInitializeAArch64AsmPrinter();
  // LLVMInitializeX86AsmPrinter();
  // LLVMInitializeARMAsmPrinter();
  // LLVMInitializeWebAssemblyAsmPrinter();

  std::string stbuf;
  llvm::raw_string_ostream sstr(stbuf);
  llvm::TargetRegistry::printRegisteredTargetsForVersion(sstr);
  LOG_DEBUG() << stbuf << std::endl;
  for (auto target : llvm::TargetRegistry::targets()) {

    llvm::Triple TargetTriple;
    TargetTriple.setArchName(target.getName());
    TargetTriple.setVendorName("PC");
    TargetTriple.setOSName("Linux");
    TargetTriple.setEnvironmentName("GNU");

    std::string Error;
    auto Target = llvm::TargetRegistry::lookupTarget(target.getName(),
                                                     TargetTriple, Error);
    if (Target) {
      LOG_DEBUG() << "target " << Target->getName() << ": "
                  << TargetTriple.getTriple() << std::endl;
    }
  }

  auto TargetTriple = llvm::sys::getDefaultTargetTriple();

  if (!generateCompiledObject(path, TargetTriple)) {
    LOG_ERROR() << "Error creating object file for " << TargetTriple
                << " in " << path << std::endl;
    return false;
  }

  TargetTriple = "wasm32-wasi";
  if (!generateCompiledObject(path, TargetTriple)) {
    LOG_ERROR() << "Error creating object file for " << TargetTriple
                << " in " << path << std::endl;
    return false;
  }

  TargetTriple = "arm-none-eabi";
  if (!generateCompiledObject(path, TargetTriple)) {
    LOG_ERROR() << "Error creating object file for " << TargetTriple
                << " in " << path << std::endl;
    return false;
  }

  // TargetTriple = "riscv32-unknown-elf";
  // if (!generateCompiledObject(path, TargetTriple)) {
  //   LOG_ERROR() << "Error creating object file" << std::endl;
  //   return false;
  // }

  return true;
}

bool StrideEnvironment::generateCompiledObject(std::string path,
                                               std::string TargetTriple) {
  auto CPU = "generic";
  auto Features = "";
  std::string Error;
  llvm::Triple triple(llvm::Triple::normalize(TargetTriple));
#if LLVM_VERSION_MAJOR >= 20
  auto Target = llvm::TargetRegistry::lookupTarget(triple, Error);
#else
  auto Target = llvm::TargetRegistry::lookupTarget(triple.str(), Error);
#endif
  // Print an error and exit if we couldn't find the requested target.
  // This generally occurs if we've forgotten to initialise the
  // TargetRegistry or we have a bogus target triple.
  if (!Target) {
    LOG_ERROR() << "No LLVM target for " << TargetTriple << ": " << Error
                << std::endl;
    return false;
  }
  llvm::TargetOptions opt;
  opt.FunctionSections = true;
  opt.DataSections = true;
  if (triple.getEnvironment() == llvm::Triple::EABIHF) {
    opt.FloatABIType = llvm::FloatABI::Hard;
  }
#if LLVM_VERSION_MAJOR >= 16
  auto RM = std::optional<llvm::Reloc::Model>();
  auto CM = std::nullopt;
#else
  auto RM = llvm::Optional<llvm::Reloc::Model>();
  auto CM = llvm::Optional<llvm::CodeModel::Model>();
#endif
#if LLVM_VERSION_MAJOR >= 20
  auto TargetMachine =
      Target->createTargetMachine(triple, CPU, Features, opt, RM, CM,
                                  llvm::CodeGenOptLevel::Default);
  mStrideEnv.TheModule->setDataLayout(TargetMachine->createDataLayout());
  mStrideEnv.TheModule->setTargetTriple(triple);
#elif LLVM_VERSION_MAJOR >= 18
  auto TargetMachine =
      Target->createTargetMachine(triple.str(), CPU, Features, opt, RM,
                                  CM, llvm::CodeGenOptLevel::Default);
  mStrideEnv.TheModule->setDataLayout(TargetMachine->createDataLayout());
  mStrideEnv.TheModule->setTargetTriple(triple.str());
#else
  auto TargetMachine =
      Target->createTargetMachine(triple.str(), CPU, Features, opt, RM,
                                  CM, llvm::CodeGenOpt::Default);
  mStrideEnv.TheModule->setDataLayout(TargetMachine->createDataLayout());
  mStrideEnv.TheModule->setTargetTriple(triple.str());
#endif

  auto fspath = std::filesystem::path(path);
  fspath.append(TargetTriple + "/");
  std::filesystem::create_directories(fspath);
  fspath.replace_filename("output.o");
  std::string Filename = fspath.string();
  std::error_code EC;
  llvm::raw_fd_ostream dest(Filename.c_str(), EC, llvm::sys::fs::OF_None);

  if (EC) {
    LOG_ERROR() << "Could not open " << Filename << ": " << EC.message()
                << std::endl;
    return false;
  }
  llvm::legacy::PassManager pass;
#if LLVM_VERSION_MAJOR >= 18
  auto FileType = llvm::CodeGenFileType::ObjectFile;
#else
  auto FileType = llvm::CGFT_ObjectFile;
#endif

  if (TargetMachine->addPassesToEmitFile(pass, dest, nullptr, FileType)) {
    LOG_ERROR() << "TargetMachine for " << TargetTriple
                << " can't emit an object file" << std::endl;
    return false;
  }

  mStrideEnv.finalizeDebugInfo();
  pass.run(*mStrideEnv.TheModule);
  dest.flush();
  return true;
}

bool StrideEnvironment::loadComponentLibrary(
    const std::string &componentName, const std::string &libPath,
    const std::vector<std::string> &allowedSymbols, std::string &err) {
  if (!m_allowNative) {
    err = "Loading native binary for component '" + componentName +
          "' is disabled; pass --allow-native";
    return false;
  }
  if (!JIT) {
    err = "JIT not initialized";
    return false;
  }
  if (!std::filesystem::exists(libPath)) {
    err = "Native library not found: " + libPath;
    return false;
  }

  std::set<std::string> allowSet;
  for (const auto &sym : allowedSymbols) {
    if (!sym.empty() && sym[0] == '@') {
      allowSet.insert(sym.substr(1));
    } else if (!sym.empty()) {
      allowSet.insert(sym);
    }
  }

  const char globalPrefix = JIT->getDataLayout().getGlobalPrefix();
  auto genOrErr = llvm::orc::DynamicLibrarySearchGenerator::Load(
      libPath.c_str(), globalPrefix,
      [allowSet, globalPrefix](const llvm::orc::SymbolStringPtr &symPtr) {
        std::string name((*symPtr).begin(), (*symPtr).end());
        if (globalPrefix != '\0' && !name.empty() &&
            name[0] == globalPrefix) {
          name = name.substr(1);
        }
        return allowSet.find(name) != allowSet.end();
      });
  if (!genOrErr) {
    err = llvm::toString(genOrErr.takeError());
    return false;
  }

  std::string jdName = "pkg:" + componentName;
  llvm::orc::JITDylib *pkgJD = JIT->getJITDylibByName(jdName);
  if (!pkgJD) {
    auto created = JIT->createJITDylib(jdName);
    if (!created) {
      err = llvm::toString(created.takeError());
      return false;
    }
    pkgJD = &*created;
    JIT->getMainJITDylib().addToLinkOrder(*pkgJD);
  }
  pkgJD->addGenerator(std::move(*genOrErr));
  return true;
}

bool StrideEnvironment::loadLibrary(const char *libName, std::string &err) {
  // The system loader finds a library by its bare name: the search paths are
  // its own. LoadLibraryPermanently returns true on failure.
  if (llvm::sys::DynamicLibrary::LoadLibraryPermanently(libName, &err)) {
    return false;
  }
  LOG_DEBUG() << "Loaded library " << libName << std::endl;
  return true;
}

llvm::Expected<llvm::orc::ExecutorAddr>
StrideEnvironment::getFunction(std::string functionName) {
  if (!JIT) {
    return llvm::make_error<llvm::StringError>("JIT not available",
                                               llvm::inconvertibleErrorCode());
  }
  std::string apiErr;
  if (!isDirectApiCallable(functionName, &apiErr)) {
    return llvm::make_error<llvm::StringError>(apiErr,
                                               llvm::inconvertibleErrorCode());
  }
  auto EntrySym = JIT->lookup(functionName.c_str());
  if (!EntrySym) {
    // A polymorphic module is generated under mangled names. Resolve its
    // Stride name when only one variant exists.
    if (auto mangled = mStrideEnv.mangler.resolveUnique(functionName)) {
      llvm::consumeError(EntrySym.takeError());
      auto mangledSym = JIT->lookup(*mangled);
      if (!mangledSym) {
        return mangledSym.takeError();
      }
#if LLVM_VERSION_MAJOR >= 15
      return *mangledSym;
#else
      return llvm::orc::ExecutorAddr(mangledSym->getAddress());
#endif
    }
    return EntrySym.takeError();
  }
#if LLVM_VERSION_MAJOR >= 15
  return *EntrySym;
#else
  return llvm::orc::ExecutorAddr(EntrySym->getAddress());
#endif
}

template std::optional<int32_t>
StrideEnvironment::getStateVar<int32_t>(const void *, const std::string &,
                                        std::optional<int>,
                                        const std::string &) const;
template std::optional<double>
StrideEnvironment::getStateVar<double>(const void *, const std::string &,
                                       std::optional<int>,
                                       const std::string &) const;

template bool StrideEnvironment::setStateVar<int32_t>(void *,
                                                      const std::string &,
                                                      int32_t,
                                                      std::optional<int>,
                                                      const std::string &);
template bool StrideEnvironment::setStateVar<double>(void *,
                                                     const std::string &,
                                                     double, std::optional<int>,
                                                     const std::string &);

template std::optional<bool>
StrideEnvironment::getStateVar<bool>(const void *, const std::string &,
                                     std::optional<int>,
                                     const std::string &) const;
template bool StrideEnvironment::setStateVar<bool>(void *, const std::string &,
                                                   bool, std::optional<int>,
                                                   const std::string &);

template std::optional<float>
StrideEnvironment::getStateVar<float>(const void *, const std::string &,
                                      std::optional<int>,
                                      const std::string &) const;
template bool StrideEnvironment::setStateVar<float>(void *, const std::string &,
                                                    float, std::optional<int>,
                                                    const std::string &);

template std::optional<int64_t>
StrideEnvironment::getStateVar<int64_t>(const void *, const std::string &,
                                        std::optional<int>,
                                        const std::string &) const;
template bool StrideEnvironment::setStateVar<int64_t>(void *,
                                                      const std::string &,
                                                      int64_t,
                                                      std::optional<int>,
                                                      const std::string &);

template std::optional<uint32_t>
StrideEnvironment::getStateVar<uint32_t>(const void *, const std::string &,
                                         std::optional<int>,
                                         const std::string &) const;
template bool StrideEnvironment::setStateVar<uint32_t>(void *,
                                                       const std::string &,
                                                       uint32_t,
                                                       std::optional<int>,
                                                       const std::string &);

template std::optional<int8_t>
StrideEnvironment::getStateVar<int8_t>(const void *, const std::string &,
                                       std::optional<int>,
                                       const std::string &) const;
template bool StrideEnvironment::setStateVar<int8_t>(void *,
                                                     const std::string &,
                                                     int8_t, std::optional<int>,
                                                     const std::string &);

template std::optional<uint8_t>
StrideEnvironment::getStateVar<uint8_t>(const void *, const std::string &,
                                        std::optional<int>,
                                        const std::string &) const;
template bool StrideEnvironment::setStateVar<uint8_t>(void *,
                                                      const std::string &,
                                                      uint8_t,
                                                      std::optional<int>,
                                                      const std::string &);

template std::optional<int16_t>
StrideEnvironment::getStateVar<int16_t>(const void *, const std::string &,
                                        std::optional<int>,
                                        const std::string &) const;
template bool StrideEnvironment::setStateVar<int16_t>(void *,
                                                      const std::string &,
                                                      int16_t,
                                                      std::optional<int>,
                                                      const std::string &);

template std::optional<uint16_t>
StrideEnvironment::getStateVar<uint16_t>(const void *, const std::string &,
                                         std::optional<int>,
                                         const std::string &) const;
template bool StrideEnvironment::setStateVar<uint16_t>(void *,
                                                       const std::string &,
                                                       uint16_t,
                                                       std::optional<int>,
                                                       const std::string &);

template std::optional<uint64_t>
StrideEnvironment::getStateVar<uint64_t>(const void *, const std::string &,
                                         std::optional<int>,
                                         const std::string &) const;
template bool StrideEnvironment::setStateVar<uint64_t>(void *,
                                                       const std::string &,
                                                       uint64_t,
                                                       std::optional<int>,
                                                       const std::string &);

template std::optional<std::string>
StrideEnvironment::getStateVar<std::string>(const void *, const std::string &,
                                            std::optional<int>,
                                            const std::string &) const;
template bool StrideEnvironment::setStateVar<std::string>(void *,
                                                          const std::string &,
                                                          std::string,
                                                          std::optional<int>,
                                                          const std::string &);

template std::optional<StrideStringView>
StrideEnvironment::getStateVar<StrideStringView>(const void *,
                                                 const std::string &,
                                                 std::optional<int>,
                                                 const std::string &) const;
template bool StrideEnvironment::setStateVar<StrideStringView>(
    void *, const std::string &, StrideStringView, std::optional<int>,
    const std::string &);

bool StrideEnvironment::emitClockStart(
    const std::vector<ClockOperation> &operations, unsigned registerBits,
    std::string &error) {
  if (!mStrideEnv.TheModule) {
    error = "no module to emit the clock start-up into";
    return false;
  }
  return strd::emitClockStart(*mStrideEnv.TheModule, operations, registerBits,
                              error) != nullptr;
}

void StrideEnvironment::emitDomainStateBuffers() {
  if (!mStrideEnv.TheModule || !mStrideEnv.TheContext) {
    return;
  }
  auto &ctx = *mStrideEnv.TheContext;
  auto *i8 = llvm::Type::getInt8Ty(ctx);
  for (const auto &[instance, info] : mStrideEnv.stateStructMap) {
    if (!instance || info.allocSize == 0) {
      continue;
    }
    if (instance->getNodeType() != AST::Declaration) {
      continue;
    }
    auto decl = std::static_pointer_cast<DeclarationNode>(instance);
    const std::string &entType = decl->getEntityType();
    if (entType != "domain" && entType != "_domainDefinition") {
      continue;
    }
    std::string symName = "__stride_" + decl->getName() + "_state";
    if (mStrideEnv.TheModule->getGlobalVariable(symName)) {
      continue;
    }
    // Aligned like the struct (16- and 32-bit fields fault unaligned on
    // some cores) and to the cache line when the core has one
    const size_t alignment = getStateAlignment(decl->getName());
    const size_t size =
        (info.allocSize + alignment - 1) / alignment * alignment;
    auto *arrTy = llvm::ArrayType::get(i8, size);
    auto *gv = new llvm::GlobalVariable(
        *mStrideEnv.TheModule, arrTy, false, llvm::GlobalValue::ExternalLinkage,
        llvm::ConstantAggregateZero::get(arrTy), symName);
    gv->setAlignment(llvm::MaybeAlign(alignment));
  }
}

namespace {
std::string manifestJsonString(const std::string &text) {
  std::string out = "\"";
  for (char c : text) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    default:
      if (static_cast<unsigned char>(c) < 0x20) {
        char escaped[8];
        std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
        out += escaped;
      } else {
        out += c;
      }
    }
  }
  return out + "\"";
}

std::string manifestNumber(double value) {
  if (std::isnan(value)) {
    return "null";
  }
  std::ostringstream ss;
  ss.precision(17);
  ss << value;
  return ss.str();
}

// _DomainExecution's value of a domain's execution property (0 when absent)
int domainExecutionValue(const std::shared_ptr<DeclarationNode> &decl) {
  auto exec = decl ? decl->getPropertyValue("execution") : nullptr;
  if (!exec || exec->getNodeType() == AST::None) {
    return 0;
  }
  if (exec->getNodeType() == AST::Int) {
    return static_cast<int>(
        std::static_pointer_cast<ValueNode>(exec)->getIntValue());
  }
  std::string name;
  if (auto origin = exec->getCompilerProperty("resolvedFrom")) {
    if (origin->getNodeType() == AST::Declaration) {
      name = std::static_pointer_cast<DeclarationNode>(origin)->getName();
    }
  }
  if (name.empty()) {
    name = ASTQuery::getNodeName(exec);
  }
  static const std::pair<const char *, int> kModes[] = {
      {"ExecutionCooperative", 0}, {"ExecutionInterrupt", 1},
      {"ExecutionThread", 2},      {"ExecutionInline", 3},
      {"ExecutionHardware", 4}};
  for (const auto &[modeName, value] : kModes) {
    if (name.find(modeName) != std::string::npos) {
      return value;
    }
  }
  return 0;
}

// A domain's rate: -1 one-shot, 0 continuous, NaN none (asynchronous)
double domainRateValue(const std::shared_ptr<DeclarationNode> &decl) {
  auto rate = decl ? decl->getPropertyValue("rate") : nullptr;
  if (!rate) {
    return -1.0;
  }
  if (rate->getNodeType() == AST::Int || rate->getNodeType() == AST::Real) {
    return std::static_pointer_cast<ValueNode>(rate)->toReal();
  }
  return std::numeric_limits<double>::quiet_NaN();
}

// A domain function a table entry can call: no arguments, or the state block
bool tableCallable(const llvm::Function *fn) {
  if (!fn) {
    return true;
  }
  if (fn->arg_size() > 1) {
    return false;
  }
  return fn->arg_size() == 0 || fn->getArg(0)->getType()->isPointerTy();
}
} // namespace

std::vector<StrideEnvironment::ProgramDomain>
StrideEnvironment::programDomains() const {
  std::vector<ProgramDomain> result;
  if (!mStrideEnv.TheModule) {
    return result;
  }
  // The domain declarations, in program order
  std::vector<std::shared_ptr<DeclarationNode>> decls;
  std::set<std::string> seen;
  auto collect = [&](const ASTNode &tree) {
    if (!tree) {
      return;
    }
    for (const auto &node : tree->getChildren()) {
      if (node->getNodeType() != AST::Declaration) {
        continue;
      }
      auto decl = std::static_pointer_cast<DeclarationNode>(node);
      const std::string &type = decl->getEntityType();
      if ((type == "_domainDefinition" || type == "domain" ||
           type == "gameDefinition") &&
          seen.insert(decl->getName()).second) {
        decls.push_back(decl);
      }
    }
  };
  for (const auto &tree : m_trees) {
    collect(tree);
  }
  collect(mStrideEnv.m_tree);

  // The values domainSettings give runtime settings
  const ResourcePlan plan = resourcePlan();
  auto givenSettings = [&](const std::string &domainName,
                           std::vector<std::pair<std::string, double>> &out) {
    auto it = plan.runtimeSettings.find(domainName);
    if (it == plan.runtimeSettings.end()) {
      return;
    }
    for (const auto &setting : it->second) {
      if (setting.given &&
          std::none_of(out.begin(), out.end(), [&](const auto &entry) {
            return entry.first == setting.name;
          })) {
        out.emplace_back(setting.name, setting.value);
      }
    }
  };

  auto &module = *mStrideEnv.TheModule;
  for (const auto &decl : decls) {
    const std::string &name = decl->getName();
    if (mStrideEnv.parentTickedDomains.count(name)) {
      continue;
    }
    auto *process = module.getFunction(name + "_process");
    if (!process || process->isDeclaration()) {
      continue;
    }
    auto *init = module.getFunction(name + "_init");
    auto *reset = module.getFunction(name + "_reset");
    auto *stop = module.getFunction(name + "_stop");
    auto *load = module.getFunction(name + "_load");
    if (!tableCallable(process) || !tableCallable(init) ||
        !tableCallable(reset) || !tableCallable(stop) ||
        (load && load->arg_size() != 0)) {
      continue; // takes external arguments: only its host can call it
    }
    ProgramDomain domain;
    domain.name = name;
    if (auto parent = decl->getPropertyValue("parentDomain");
        parent && parent->getNodeType() != AST::None) {
      domain.parent = ASTQuery::getNodeName(parent);
    }
    if (auto driver = decl->getPropertyValue("driver");
        driver && driver->getNodeType() == AST::String) {
      domain.driver =
          std::static_pointer_cast<ValueNode>(driver)->getStringValue();
    }
    domain.rate = domainRateValue(decl);
    domain.rateSetting =
        StrideGenerator::runtimeRateSetting(name, mStrideEnv.m_tree);
    if (!domain.rateSetting.empty()) {
      domain.rateDomain = name;
      domain.rateDefault = domain.rate;
    } else {
      // A subdomain it runs whose rate is a runtime setting (the sample
      // domain of an audio block domain): the runtime writes its rate
      for (const auto &child : decls) {
        auto parent = child->getPropertyValue("parentDomain");
        if (!parent || ASTQuery::getNodeName(parent) != name ||
            !mStrideEnv.parentTickedDomains.count(child->getName())) {
          continue;
        }
        std::string setting = StrideGenerator::runtimeRateSetting(
            child->getName(), mStrideEnv.m_tree);
        if (!setting.empty()) {
          domain.rateSetting = setting;
          domain.rateDomain = child->getName();
          domain.rateDefault = domainRateValue(child);
          break;
        }
      }
    }
    domain.execution = domainExecutionValue(decl);
    domain.stateSize = getStateAllocSize(name);
    domain.stateAlign = domain.stateSize ? getStateAlignment(name) : 1;
    domain.hasLoad = load && !load->isDeclaration();
    domain.hasInit = init && !init->isDeclaration();
    domain.hasReset = reset && !reset->isDeclaration();
    domain.hasProcess = true;
    domain.hasStop = stop && !stop->isDeclaration();
    // Its own settings, then those of the subdomains its process runs,
    // which have no entry of their own
    givenSettings(name, domain.settings);
    for (const auto &child : decls) {
      auto parent = child->getPropertyValue("parentDomain");
      if (parent && ASTQuery::getNodeName(parent) == name &&
          mStrideEnv.parentTickedDomains.count(child->getName())) {
        givenSettings(child->getName(), domain.settings);
      }
    }
    result.push_back(domain);
  }
  return result;
}

bool StrideEnvironment::emitDomainTable() {
  if (!mStrideEnv.TheModule || !mStrideEnv.TheContext) {
    return false;
  }
  auto &module = *mStrideEnv.TheModule;
  if (module.getGlobalVariable("stride_program_domains")) {
    return true;
  }
  auto &ctx = *mStrideEnv.TheContext;
  auto *ptrTy = llvm::PointerType::get(ctx, 0);
  auto *i32 = llvm::Type::getInt32Ty(ctx);
  auto *f64 = llvm::Type::getDoubleTy(ctx);
  auto *voidTy = llvm::Type::getVoidTy(ctx);
  // StrideDomainInfo, field for field
  auto *infoTy = llvm::StructType::create(
      ctx,
      {ptrTy, ptrTy, ptrTy, f64, i32, i32, i32, ptrTy, ptrTy, ptrTy, ptrTy,
       ptrTy, ptrTy, ptrTy, ptrTy, i32},
      "StrideDomainInfo");
  // StrideDomainSetting
  auto *settingTy =
      llvm::StructType::create(ctx, {ptrTy, f64}, "StrideDomainSetting");
  auto *nullPtr = llvm::ConstantPointerNull::get(ptrTy);

  auto cString = [&](const std::string &text) -> llvm::Constant * {
    if (text.empty()) {
      return nullPtr;
    }
    auto *data = llvm::ConstantDataArray::getString(ctx, text, true);
    auto *gv = new llvm::GlobalVariable(module, data->getType(), true,
                                        llvm::GlobalValue::PrivateLinkage,
                                        data, "__stride_dt_str");
    gv->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
    return llvm::ConstantExpr::getPointerCast(gv, ptrTy);
  };
  // void(void *state), calling the domain function with or without state
  auto thunk = [&](const std::string &domain,
                   const std::string &suffix) -> llvm::Constant * {
    llvm::Function *target = module.getFunction(domain + suffix);
    if (!target || target->isDeclaration()) {
      return nullPtr;
    }
    auto *thunkTy = llvm::FunctionType::get(voidTy, {ptrTy}, false);
    auto *fn = llvm::Function::Create(thunkTy, llvm::GlobalValue::InternalLinkage,
                                      "__stride_dt_" + domain + suffix, module);
    auto *entry = llvm::BasicBlock::Create(ctx, "entry", fn);
    llvm::IRBuilder<> builder(entry);
    llvm::SmallVector<llvm::Value *, 1> args;
    if (target->arg_size() == 1) {
      llvm::Value *state = fn->getArg(0);
      if (state->getType() != target->getArg(0)->getType()) {
        state = builder.CreatePointerCast(state, target->getArg(0)->getType());
      }
      args.push_back(state);
    }
    builder.CreateCall(target, args);
    builder.CreateRetVoid();
    return llvm::ConstantExpr::getPointerCast(fn, ptrTy);
  };

  std::vector<llvm::Constant *> entries;
  for (const auto &domain : programDomains()) {
    // A runtime rate: the variable the domain's code reads it from, made
    // here when no code has used it yet
    llvm::Constant *rateVariable = nullPtr;
    if (!domain.rateSetting.empty() && mStrideEnv.typesMap.count("Real") &&
        mStrideEnv.realType()->isDoubleTy()) {
      rateVariable = llvm::ConstantExpr::getPointerCast(
          StrideGenerator::domainRateVariable(domain.rateDomain,
                                              domain.rateDefault, mStrideEnv),
          ptrTy);
    }
    // The values domainSettings give its runtime settings
    llvm::Constant *settings = nullPtr;
    if (!domain.settings.empty()) {
      std::vector<llvm::Constant *> items;
      for (const auto &[settingName, value] : domain.settings) {
        items.push_back(llvm::ConstantStruct::get(
            settingTy,
            {cString(settingName), llvm::ConstantFP::get(f64, value)}));
      }
      auto *arrayTy = llvm::ArrayType::get(settingTy, items.size());
      auto *gv = new llvm::GlobalVariable(
          module, arrayTy, true, llvm::GlobalValue::PrivateLinkage,
          llvm::ConstantArray::get(arrayTy, items),
          "__stride_dt_settings_" + domain.name);
      settings = llvm::ConstantExpr::getPointerCast(gv, ptrTy);
    }
    entries.push_back(llvm::ConstantStruct::get(
        infoTy,
        {cString(domain.name), cString(domain.parent), cString(domain.driver),
         llvm::ConstantFP::get(f64, domain.rate),
         llvm::ConstantInt::get(i32, domain.execution),
         llvm::ConstantInt::get(i32, domain.stateSize),
         llvm::ConstantInt::get(i32, domain.stateAlign),
         thunk(domain.name, "_load"), thunk(domain.name, "_init"),
         thunk(domain.name, "_reset"), thunk(domain.name, "_process"),
         thunk(domain.name, "_stop"),
         cString(rateVariable == nullPtr ? std::string() : domain.rateSetting),
         rateVariable, settings,
         llvm::ConstantInt::get(i32, domain.settings.size())}));
  }
  auto *tableTy = llvm::ArrayType::get(infoTy, entries.size());
  auto *table = new llvm::GlobalVariable(
      module, tableTy, true, llvm::GlobalValue::ExternalLinkage,
      llvm::ConstantArray::get(tableTy, entries), "stride_program_domains");
  table->setAlignment(llvm::MaybeAlign(8));
  new llvm::GlobalVariable(
      module, i32, true, llvm::GlobalValue::ExternalLinkage,
      llvm::ConstantInt::get(i32, entries.size()), "stride_program_domain_count");
  return true;
}

const StrideDomainInfo *StrideEnvironment::domainTable(uint32_t *count) {
  if (count) {
    *count = 0;
  }
  if (!JIT) {
    return nullptr;
  }
  auto tableSym = JIT->lookup("stride_program_domains");
  if (!tableSym) {
    llvm::consumeError(tableSym.takeError());
    return nullptr;
  }
  auto countSym = JIT->lookup("stride_program_domain_count");
  if (!countSym) {
    llvm::consumeError(countSym.takeError());
    return nullptr;
  }
#if LLVM_VERSION_MAJOR >= 15
  auto *table = tableSym->toPtr<const StrideDomainInfo *>();
  const auto *entries = countSym->toPtr<const uint32_t *>();
#else
  auto *table =
      reinterpret_cast<const StrideDomainInfo *>(tableSym->getAddress());
  const auto *entries =
      reinterpret_cast<const uint32_t *>(countSym->getAddress());
#endif
  if (count) {
    *count = *entries;
  }
  return table;
}

ResourcePlan StrideEnvironment::resourcePlan() const {
  return ResourceResolver::resolve(mStrideEnv.m_tree);
}

std::string StrideEnvironment::programManifest() const {
  const ResourcePlan plan = resourcePlan();
  auto stringList = [](const std::vector<std::string> &items) {
    std::string out = "[";
    for (size_t i = 0; i < items.size(); ++i) {
      out += (i ? ", " : "") + manifestJsonString(items[i]);
    }
    return out + "]";
  };
  std::ostringstream ss;
  ss << "{\n";
  ss << "  \"manifestVersion\": 1,\n";
  ss << "  \"source\": " << manifestJsonString(m_primarySourcePath) << ",\n";
  ss << "  \"target\": " << manifestJsonString(m_targetTriple) << ",\n";
  ss << "  \"domains\": [";
  bool first = true;
  for (const auto &domain : programDomains()) {
    ss << (first ? "\n" : ",\n");
    first = false;
    ss << "    {\"name\": " << manifestJsonString(domain.name)
       << ", \"parent\": "
       << (domain.parent.empty() ? "null" : manifestJsonString(domain.parent))
       << ", \"driver\": "
       << (domain.driver.empty() ? "null" : manifestJsonString(domain.driver))
       << ", \"defaultRate\": " << manifestNumber(domain.rate)
       << ", \"rateSetting\": "
       << (domain.rateSetting.empty() ? "null"
                                      : manifestJsonString(domain.rateSetting))
       << ", \"execution\": " << domain.execution
       << ", \"stateSize\": " << domain.stateSize
       << ", \"stateAlign\": " << domain.stateAlign << ", \"functions\": [";
    bool firstFn = true;
    for (const auto &[has, fn] :
         {std::pair<bool, const char *>{domain.hasLoad, "load"},
          {domain.hasInit, "init"},
          {domain.hasReset, "reset"},
          {domain.hasProcess, "process"},
          {domain.hasStop, "stop"}}) {
      if (has) {
        ss << (firstFn ? "" : ", ") << "\"" << fn << "\"";
        firstFn = false;
      }
    }
    ss << "], \"settings\": [";
    bool firstSetting = true;
    auto settingsIt = plan.runtimeSettings.find(domain.name);
    if (settingsIt != plan.runtimeSettings.end()) {
      for (const auto &setting : settingsIt->second) {
        ss << (firstSetting ? "" : ", ") << "{\"name\": "
           << manifestJsonString(setting.name)
           << ", \"label\": " << manifestJsonString(setting.label)
           << ", \"resource\": " << manifestJsonString(setting.resource)
           << ", \"default\": " << manifestNumber(setting.defaultValue)
           << ", \"minimum\": " << manifestNumber(setting.minimum)
           << ", \"maximum\": " << manifestNumber(setting.maximum)
           << ", \"possibleValues\": [";
        for (size_t i = 0; i < setting.possibleValues.size(); ++i) {
          ss << (i ? ", " : "") << manifestNumber(setting.possibleValues[i]);
        }
        ss << "]}";
        firstSetting = false;
      }
    }
    ss << "]}";
  }
  ss << (first ? "],\n" : "\n  ],\n");
  ss << "  \"activeResources\": "
     << stringList(std::vector<std::string>(plan.activeResources.begin(),
                                            plan.activeResources.end()))
     << ",\n";
  ss << "  \"runtimeSources\": " << stringList(plan.runtimeSources) << ",\n";
  ss << "  \"nativeDependencies\": [";
  first = true;
  for (const auto &native : plan.natives()) {
    ss << (first ? "\n" : ",\n");
    first = false;
    ss << "    {\"name\": " << manifestJsonString(native.name)
       << ", \"packageVersion\": " << manifestJsonString(native.packageVersion)
       << ", \"url\": " << manifestJsonString(native.url)
       << ", \"sha256\": " << manifestJsonString(native.sha256)
       << ", \"cmakeTarget\": " << manifestJsonString(native.cmakeTarget)
       << ", \"cmakeOptions\": " << stringList(native.cmakeOptions)
       << ", \"license\": " << manifestJsonString(native.license)
       << ", \"homepage\": " << manifestJsonString(native.homepage) << "}";
  }
  ss << (first ? "],\n" : "\n  ],\n");
  // The functions the program calls but does not define: the platform
  // functions its runtime (or host) provides
  std::set<std::string> externals;
  if (mStrideEnv.TheModule) {
    for (const auto &fn : mStrideEnv.TheModule->functions()) {
      if (fn.isDeclaration() && !fn.isIntrinsic() && !fn.use_empty()) {
        externals.insert(fn.getName().str());
      }
    }
  }
  ss << "  \"externalFunctions\": [";
  first = true;
  for (const auto &name : externals) {
    ss << (first ? "" : ", ") << manifestJsonString(name);
    first = false;
  }
  ss << "]\n}\n";
  return ss.str();
}

bool StrideEnvironment::emitObjectFile(const std::string &outputPath,
                                       const std::string &targetTriple,
                                       const std::string &cpu,
                                       const std::string &features,
                                       const std::string &relocModel,
                                       const std::string &codeModel) {
  mStrideEnv.finalizeDebugInfo();
  if (m_optimizeCode && !m_moduleOptimized && m_optimizationLevel > 0) {
    optimizeModule();
  }
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargets();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmParsers();
  llvm::InitializeAllAsmPrinters();

  std::string tripleStr =
      targetTriple.empty() ? llvm::sys::getDefaultTargetTriple() : targetTriple;
  // Normalized, so a 3-part triple keeps its environment (eabihf).
  llvm::Triple theTriple(llvm::Triple::normalize(tripleStr));

  std::string error;
#if LLVM_VERSION_MAJOR >= 20
  const llvm::Target *target =
      llvm::TargetRegistry::lookupTarget(theTriple, error);
#else
  const llvm::Target *target =
      llvm::TargetRegistry::lookupTarget(theTriple.str(), error);
#endif
  if (!target) {
    LOG_ERROR() << "Unable to lookup LLVM target for triple '" << tripleStr
                << "': " << error << std::endl;
    return false;
  }

  std::string targetCPU = cpu.empty() ? "generic" : cpu;
  if (targetCPU == "x86_64") {
    targetCPU = "x86-64";
  }
  std::string targetFeatures = features;

  llvm::TargetOptions opt;
  opt.FunctionSections = true;
  opt.DataSections = true;
  if (theTriple.getEnvironment() == llvm::Triple::EABIHF) {
    opt.FloatABIType = llvm::FloatABI::Hard;
  }
#if LLVM_VERSION_MAJOR >= 16
  std::optional<llvm::Reloc::Model> rm;
#else
  llvm::Optional<llvm::Reloc::Model> rm;
#endif
  if (relocModel == "static") {
    rm = llvm::Reloc::Static;
  } else if (relocModel == "pic") {
    rm = llvm::Reloc::PIC_;
  } else if (relocModel == "dynamic-no-pic") {
    rm = llvm::Reloc::DynamicNoPIC;
  } else if (relocModel == "ropi") {
    rm = llvm::Reloc::ROPI;
  } else if (relocModel == "rwpi") {
    rm = llvm::Reloc::RWPI;
  } else if (relocModel == "ropi-rwpi") {
    rm = llvm::Reloc::ROPI_RWPI;
  }

#if LLVM_VERSION_MAJOR >= 16
  std::optional<llvm::CodeModel::Model> cm;
#else
  llvm::Optional<llvm::CodeModel::Model> cm;
#endif
  if (codeModel == "tiny") {
    cm = llvm::CodeModel::Tiny;
  } else if (codeModel == "small") {
    cm = llvm::CodeModel::Small;
  } else if (codeModel == "kernel") {
    cm = llvm::CodeModel::Kernel;
  } else if (codeModel == "medium") {
    cm = llvm::CodeModel::Medium;
  } else if (codeModel == "large") {
    cm = llvm::CodeModel::Large;
  }

#if LLVM_VERSION_MAJOR >= 18
  llvm::CodeGenOptLevel codegenOpt = llvm::CodeGenOptLevel::Default;
  if (m_optimizationLevel == 0 || m_buildType == BuildType::Debug) {
    codegenOpt = llvm::CodeGenOptLevel::None;
  } else if (m_optimizationLevel == 1) {
    codegenOpt = llvm::CodeGenOptLevel::Less;
  } else if (m_optimizationLevel == 3) {
    codegenOpt = llvm::CodeGenOptLevel::Aggressive;
  }
#else
  llvm::CodeGenOpt::Level codegenOpt = llvm::CodeGenOpt::Default;
  if (m_optimizationLevel == 0 || m_buildType == BuildType::Debug) {
    codegenOpt = llvm::CodeGenOpt::None;
  } else if (m_optimizationLevel == 1) {
    codegenOpt = llvm::CodeGenOpt::Less;
  } else if (m_optimizationLevel == 3) {
    codegenOpt = llvm::CodeGenOpt::Aggressive;
  }
#endif

#if LLVM_VERSION_MAJOR >= 20
  auto targetMachine =
      target->createTargetMachine(theTriple, targetCPU, targetFeatures, opt, rm,
                                  cm, codegenOpt);
#else
  auto targetMachine =
      target->createTargetMachine(theTriple.str(), targetCPU, targetFeatures,
                                  opt, rm, cm, codegenOpt);
#endif

  if (!targetMachine) {
    LOG_ERROR() << "Could not create TargetMachine for triple " << tripleStr
                << std::endl;
    return false;
  }

  mStrideEnv.TheModule->setDataLayout(targetMachine->createDataLayout());
#if LLVM_VERSION_MAJOR >= 20
  mStrideEnv.TheModule->setTargetTriple(theTriple);
#else
  mStrideEnv.TheModule->setTargetTriple(theTriple.str());
#endif

  std::filesystem::path outPath(outputPath);
  if (outPath.has_parent_path()) {
    std::filesystem::create_directories(outPath.parent_path());
  }

  std::error_code ec;
  llvm::raw_fd_ostream dest(outputPath, ec, llvm::sys::fs::OF_None);
  if (ec) {
    LOG_ERROR() << "Could not open output object file: " << ec.message()
                << std::endl;
    return false;
  }

  llvm::legacy::PassManager pass;
#if LLVM_VERSION_MAJOR >= 18
  auto fileType = llvm::CodeGenFileType::ObjectFile;
#else
  auto fileType = llvm::CGFT_ObjectFile;
#endif

  if (targetMachine->addPassesToEmitFile(pass, dest, nullptr, fileType)) {
    LOG_ERROR() << "TargetMachine cannot emit an object file for " << tripleStr
                << std::endl;
    return false;
  }

  mStrideEnv.finalizeDebugInfo();
  pass.run(*mStrideEnv.TheModule);
  dest.flush();
  return true;
}

static std::string toUpperSnake(const std::string &str) {
  std::string result;
  for (size_t i = 0; i < str.size(); ++i) {
    char c = str[i];
    if (std::isupper(static_cast<unsigned char>(c)) && i > 0 &&
        !std::isupper(static_cast<unsigned char>(str[i - 1])) &&
        str[i - 1] != '_') {
      result += '_';
    }
    result += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return result;
}

std::string
StrideEnvironment::generateCHeaderString(const std::string &domainName) const {
  std::ostringstream ss;
  std::string guardBase =
      domainName.empty() ? "STRIDE_GENERATED" : toUpperSnake(domainName);
  std::string guard = guardBase + "_H";

  ss << "/* Auto-generated by Stride Compiler - Do Not Edit */\n";
  ss << "#ifndef " << guard << "\n";
  ss << "#define " << guard << "\n\n";
  ss << "#include <stdint.h>\n";
  ss << "#include <stdbool.h>\n";
  ss << "#include <stddef.h>\n";
  const bool hasDomainTable =
      mStrideEnv.TheModule &&
      mStrideEnv.TheModule->getGlobalVariable("stride_program_domains");
  if (hasDomainTable) {
    ss << "#include \"stride_domain_table.h\"\n";
  }
  ss << "\n";
  ss << "#ifdef STRIDERUNTIME_STRING_H\n";
  ss << "using StrideStringView = strd::StrideStringView;\n";
  ss << "#elif !defined(STRIDE_STRING_VIEW_DEFINED)\n";
  ss << "#define STRIDE_STRING_VIEW_DEFINED\n";
  ss << "typedef struct StrideStringView {\n";
  ss << "  const char *data;\n";
  ss << "  int32_t length;\n";
  ss << "} StrideStringView;\n";
  ss << "#endif\n\n";
  ss << "#ifdef __cplusplus\n";
  ss << "extern \"C\" {\n";
  ss << "#endif\n\n";

  auto strTyIt = mStrideEnv.typesMap.find(DataTypes::String);
  llvm::Type *strTy =
      (strTyIt != mStrideEnv.typesMap.end()) ? strTyIt->second : nullptr;
  auto llvmTypeToCType = [&](llvm::Type *ty) -> std::string {
    if (!ty)
      return "double";
    if (ty == strTy)
      return "StrideStringView";
    if (ty->isIntegerTy(1))
      return "bool";
    if (ty->isIntegerTy(8))
      return "int8_t";
    if (ty->isIntegerTy(16))
      return "int16_t";
    if (ty->isIntegerTy(32))
      return "int32_t";
    if (ty->isIntegerTy(64))
      return "int64_t";
    if (ty->isFloatTy())
      return "float";
    if (ty->isDoubleTy())
      return "double";
    return "double";
  };

  // Collect target domain names
  std::vector<std::string> domains;
  if (!domainName.empty()) {
    domains.push_back(domainName);
  } else {
    for (const auto &t : m_trees) {
      if (!t)
        continue;
      for (const auto &node : t->getChildren()) {
        if (node->getNodeType() == AST::Declaration) {
          auto decl = std::static_pointer_cast<DeclarationNode>(node);
          std::string entType = decl->getEntityType();
          if (entType == "_domainDefinition" || entType == "domain") {
            if (std::find(domains.begin(), domains.end(), decl->getName()) ==
                domains.end()) {
              domains.push_back(decl->getName());
            }
          }
        }
      }
    }
    if (mStrideEnv.m_tree) {
      for (const auto &node : mStrideEnv.m_tree->getChildren()) {
        if (node->getNodeType() == AST::Declaration) {
          auto decl = std::static_pointer_cast<DeclarationNode>(node);
          std::string entType = decl->getEntityType();
          if (entType == "_domainDefinition" || entType == "domain") {
            if (std::find(domains.begin(), domains.end(), decl->getName()) ==
                domains.end()) {
              domains.push_back(decl->getName());
            }
          }
        }
      }
    }
    // Fallback: search function protos for <domain>_process
    for (const auto &protoPair : mStrideEnv.FunctionProtos) {
      const std::string &fname = protoPair.first;
      if (fname.find("_invoker") != std::string::npos)
        continue;
      size_t pos = fname.find("_process");
      if (pos != std::string::npos) {
        std::string dom = fname.substr(0, pos);
        if (std::find(domains.begin(), domains.end(), dom) == domains.end()) {
          domains.push_back(dom);
        }
      }
    }
    // Fallback 2: search LLVM Module for any <domain>_process
    if (mStrideEnv.TheModule) {
      for (const auto &F : mStrideEnv.TheModule->functions()) {
        std::string fname = F.getName().str();
        if (fname.find("_invoker") != std::string::npos ||
            fname.rfind("llvm.", 0) == 0 || fname.rfind("__", 0) == 0)
          continue;
        size_t pos = fname.find("_process");
        if (pos != std::string::npos) {
          std::string dom = fname.substr(0, pos);
          if (std::find(domains.begin(), domains.end(), dom) == domains.end()) {
            domains.push_back(dom);
          }
        }
      }
    }
  }

  for (const auto &dom : domains) {
    std::string initFunc = dom + "_init";
    std::string resetFunc = dom + "_reset";
    std::string processFunc = dom + "_process";

    std::shared_ptr<DeclarationNode> domDecl;
    for (const auto &t : m_trees) {
      if (!t)
        continue;
      domDecl = ASTQuery::findDeclarationByName(dom, {}, t);
      if (domDecl)
        break;
    }
    if (!domDecl && mStrideEnv.m_tree) {
      domDecl = ASTQuery::findDeclarationByName(dom, {}, mStrideEnv.m_tree);
    }

    std::set<std::string> outputNames;
    if (domDecl) {
      if (auto outProp = domDecl->getPropertyValue("outputs")) {
        for (const auto &child : outProp->getChildren()) {
          if (child->getNodeType() == AST::Declaration) {
            outputNames.insert(
                std::static_pointer_cast<DeclarationNode>(child)->getName());
          }
        }
      }
    }

    // 0. The load function: the domain's onLoad, once per program
    if (mStrideEnv.TheModule &&
        mStrideEnv.TheModule->getFunction(dom + "_load")) {
      ss << "/**\n";
      ss << " * @brief Runs the onLoad streams of " << dom
         << " once per program. " << dom << "_init calls it\n";
      ss << " * first; call it earlier to load before the first instance.\n";
      ss << " */\n";
      ss << "void " << dom << "_load(void);\n\n";
    }

    // 1. Emit init function prototype
    auto initIt = mStrideEnv.FunctionProtos.find(initFunc);
    auto *initLlvm = mStrideEnv.TheModule
                         ? mStrideEnv.TheModule->getFunction(initFunc)
                         : nullptr;
    if (initIt != mStrideEnv.FunctionProtos.end()) {
      ss << "/**\n";
      ss << " * @brief Initializes or resets the " << dom << " domain state.\n";
      ss << " */\n";

      const auto &proto = initIt->second;
      auto extArgs = proto->getExternalArgs();
      auto inArgs = proto->getInArgs();
      auto outArgs = proto->getOutArgs();

      if (extArgs.empty() && inArgs.empty() && outArgs.empty()) {
        ss << "void " << initFunc << "(void);\n\n";
      } else {
        ss << "void " << initFunc << "(";
        bool first = true;
        for (const auto &arg : extArgs) {
          if (!first)
            ss << ", ";
          first = false;
          std::string typeName = llvmTypeToCType(arg.llvmType);
          ss << typeName << "* " << arg.name;
        }
        ss << ");\n\n";
      }
    } else if (initLlvm) {
      ss << "/**\n";
      ss << " * @brief Initializes or resets the " << dom << " domain state.\n";
      ss << " */\n";
      if (initLlvm->arg_empty()) {
        ss << "void " << initFunc << "(void);\n\n";
      } else {
        ss << "void " << initFunc << "(";
        bool first = true;
        for (const auto &arg : initLlvm->args()) {
          if (!first)
            ss << ", ";
          first = false;
          ss << "void* " << arg.getName().str();
        }
        ss << ");\n\n";
      }
    }

    // 1b. Emit reset function prototype
    auto resetIt = mStrideEnv.FunctionProtos.find(resetFunc);
    auto *resetLlvm = mStrideEnv.TheModule
                          ? mStrideEnv.TheModule->getFunction(resetFunc)
                          : nullptr;
    if (resetIt != mStrideEnv.FunctionProtos.end()) {
      ss << "/**\n";
      ss << " * @brief Resets the " << dom
         << " domain state and runs onReset streams.\n";
      ss << " */\n";
      const auto &proto = resetIt->second;
      auto extArgs = proto->getExternalArgs();
      auto inArgs = proto->getInArgs();
      auto outArgs = proto->getOutArgs();
      if (extArgs.empty() && inArgs.empty() && outArgs.empty()) {
        ss << "void " << resetFunc << "(void);\n\n";
      } else {
        ss << "void " << resetFunc << "(";
        bool first = true;
        for (const auto &arg : extArgs) {
          if (!first)
            ss << ", ";
          first = false;
          std::string typeName = llvmTypeToCType(arg.llvmType);
          ss << typeName << "* " << arg.name;
        }
        ss << ");\n\n";
      }
    } else if (resetLlvm) {
      ss << "/**\n";
      ss << " * @brief Resets the " << dom
         << " domain state and runs onReset streams.\n";
      ss << " */\n";
      if (resetLlvm->arg_empty()) {
        ss << "void " << resetFunc << "(void);\n\n";
      } else {
        ss << "void " << resetFunc << "(";
        bool first = true;
        for (const auto &arg : resetLlvm->args()) {
          if (!first)
            ss << ", ";
          first = false;
          ss << "void* " << arg.getName().str();
        }
        ss << ");\n\n";
      }
    }

    // 2. Emit process function prototype
    auto procIt = mStrideEnv.FunctionProtos.find(processFunc);
    auto *procLlvm = mStrideEnv.TheModule
                         ? mStrideEnv.TheModule->getFunction(processFunc)
                         : nullptr;
    if (procIt != mStrideEnv.FunctionProtos.end()) {
      const auto &proto = procIt->second;
      auto extArgs = proto->getExternalArgs();

      ss << "/**\n";
      ss << " * @brief Executes one step of the " << dom << " domain.\n";
      for (const auto &arg : extArgs) {
        bool isOut = (outputNames.count(arg.name) > 0);
        ss << " * @param[" << (isOut ? "out" : "in") << "] " << arg.name
           << "\n";
      }
      ss << " */\n";

      ss << "void " << processFunc << "(";
      if (extArgs.empty()) {
        ss << "void";
      } else {
        bool first = true;
        for (const auto &arg : extArgs) {
          if (!first)
            ss << ", ";
          first = false;
          bool isOut = (outputNames.count(arg.name) > 0);
          std::string typeName = llvmTypeToCType(arg.llvmType);
          if (isOut) {
            ss << typeName << "* " << arg.name;
          } else {
            ss << "const " << typeName << "* " << arg.name;
          }
        }
      }
      ss << ");\n\n";
    } else if (procLlvm) {
      ss << "/**\n";
      ss << " * @brief Executes one step of the " << dom << " domain.\n";
      for (const auto &arg : procLlvm->args()) {
        std::string argName = arg.getName().str();
        bool isOut = (outputNames.count(argName) > 0);
        ss << " * @param[" << (isOut ? "out" : "in") << "] " << argName << "\n";
      }
      ss << " */\n";

      ss << "void " << processFunc << "(";
      if (procLlvm->arg_empty()) {
        ss << "void";
      } else {
        bool first = true;
        for (const auto &arg : procLlvm->args()) {
          if (!first)
            ss << ", ";
          first = false;
          std::string argName = arg.getName().str();
          bool isOut = (outputNames.count(argName) > 0);
          std::string typeName = "double";
          if (isOut) {
            ss << typeName << "* " << argName;
          } else {
            ss << "const " << typeName << "* " << argName;
          }
        }
      }
      ss << ");\n\n";
    }
  }

  // Standalone functions if any
  for (const auto &protoPair : mStrideEnv.FunctionProtos) {
    const std::string &fname = protoPair.first;
    // Internal functions (__<Domain>_onLoad) are not part of the interface
    if (fname.find("_init") != std::string::npos ||
        fname.find("_reset") != std::string::npos ||
        fname.find("_process") != std::string::npos ||
        fname.find("_invoker") != std::string::npos ||
        fname.rfind("__", 0) == 0 ||
        (fname.size() > 5 &&
         fname.compare(fname.size() - 5, 5, "_stop") == 0)) {
      continue;
    }
    const auto &proto = protoPair.second;
    ss << "/**\n";
    ss << " * @brief Standalone function: " << fname << "\n";
    ss << " */\n";
    ss << "void " << fname << "(";
    bool first = true;
    for (const auto &arg : proto->getOutArgs()) {
      if (!first)
        ss << ", ";
      first = false;
      std::string typeName = llvmTypeToCType(arg.llvmType);
      ss << typeName << "* " << arg.name;
    }
    for (const auto &arg : proto->getInArgs()) {
      if (!first)
        ss << ", ";
      first = false;
      std::string typeName = llvmTypeToCType(arg.llvmType);
      ss << "const " << typeName << "* " << arg.name;
    }
    for (const auto &arg : proto->getPropertyArgs()) {
      if (!first)
        ss << ", ";
      first = false;
      std::string typeName = llvmTypeToCType(arg.llvmType);
      ss << "const " << typeName << "* " << arg.name;
    }
    for (const auto &arg : proto->getInternalArgs()) {
      if (!first)
        ss << ", ";
      first = false;
      ss << "void* " << arg.name;
    }
    for (const auto &arg : proto->getExternalArgs()) {
      if (!first)
        ss << ", ";
      first = false;
      std::string typeName = llvmTypeToCType(arg.llvmType);
      ss << typeName << "* " << arg.name;
    }
    for (const auto &arg : proto->getUsedMemberAccesses()) {
      if (!first)
        ss << ", ";
      first = false;
      std::string typeName = llvmTypeToCType(arg.llvmType);
      ss << typeName << " " << arg.name;
    }
    if (first) {
      ss << "void";
    }
    ss << ");\n\n";
  }

  if (hasDomainTable) {
    ss << "/**\n";
    ss << " * @brief The domains a runtime runs (stride_domain_table.h).\n";
    ss << " */\n";
    ss << "extern const StrideDomainInfo stride_program_domains[];\n";
    ss << "extern const uint32_t stride_program_domain_count;\n\n";
  }

  ss << "#ifdef __cplusplus\n";
  ss << "}\n";
  ss << "#endif\n\n";
  ss << "#endif /* " << guard << " */\n";

  return ss.str();
}

bool StrideEnvironment::emitCHeader(const std::string &outputPath,
                                    const std::string &domainName) const {
  std::string content = generateCHeaderString(domainName);
  if (content.empty()) {
    return false;
  }
  std::filesystem::path outPath(outputPath);
  if (outPath.has_parent_path()) {
    std::filesystem::create_directories(outPath.parent_path());
  }
  std::ofstream outFile(outputPath);
  if (!outFile.is_open()) {
    LOG_ERROR() << "Could not open C header file for writing: " << outputPath
                << std::endl;
    return false;
  }
  outFile << content;
  outFile.close();
  return true;
}

// -----------------------------------------------------------------------------
// Feature Toggle API
// -----------------------------------------------------------------------------

llvm::Error StrideEnvironment::setFeatureChoice(const std::string &group,
                                                const std::string &variant) {
  if (group.empty() || variant.empty()) {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "Feature group or variant cannot be empty.");
  }
  auto it = m_exclusiveChoices.find(group);
  if (it != m_exclusiveChoices.end()) {
    if (it->second == variant) {
      return llvm::Error::success();
    }
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "Feature conflict: variant '%s' is already active for feature group '%s'. "
        "Must call unsetFeatureChoice(\"%s\") first.",
        it->second.c_str(), group.c_str(), group.c_str());
  }
  m_exclusiveChoices[group] = variant;
  std::string qualified = group + "::" + variant;
  m_enabledFeatures.insert(qualified);
  m_enabledFeatures.insert(group);
  m_disabledFeatures.erase(qualified);
  m_disabledFeatures.erase(group);
  return llvm::Error::success();
}

llvm::Error StrideEnvironment::enableFeature(const std::string &featureName) {
  if (featureName.empty()) {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "Feature name cannot be empty.");
  }
  auto pos = featureName.find("::");
  if (pos != std::string::npos) {
    std::string group = featureName.substr(0, pos);
    std::string variant = featureName.substr(pos + 2);
    if (group.empty() || variant.empty() ||
        variant.find("::") != std::string::npos) {
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "Invalid scoped feature '%s': expected 'Group::Variant'.",
          featureName.c_str());
    }
    return setFeatureChoice(group, variant);
  }
  m_enabledFeatures.insert(featureName);
  m_disabledFeatures.erase(featureName);
  return llvm::Error::success();
}

void StrideEnvironment::unsetFeature(const std::string &featureName) {
  auto pos = featureName.find("::");
  if (pos != std::string::npos) {
    std::string group = featureName.substr(0, pos);
    std::string variant = featureName.substr(pos + 2);
    auto it = m_exclusiveChoices.find(group);
    if (it != m_exclusiveChoices.end() && it->second == variant) {
      m_exclusiveChoices.erase(it);
      m_enabledFeatures.erase(group);
    }
    m_enabledFeatures.erase(featureName);
    m_disabledFeatures.erase(featureName);
    return;
  }
  m_enabledFeatures.erase(featureName);
  m_disabledFeatures.erase(featureName);
}

void StrideEnvironment::unsetFeatureChoice(const std::string &group) {
  auto it = m_exclusiveChoices.find(group);
  if (it != m_exclusiveChoices.end()) {
    std::string qualified = group + "::" + it->second;
    m_enabledFeatures.erase(qualified);
    m_enabledFeatures.erase(group);
    m_exclusiveChoices.erase(it);
  }
}

void StrideEnvironment::disableFeature(const std::string &featureName) {
  auto pos = featureName.find("::");
  if (pos != std::string::npos) {
    std::string group = featureName.substr(0, pos);
    std::string variant = featureName.substr(pos + 2);
    auto it = m_exclusiveChoices.find(group);
    if (it != m_exclusiveChoices.end() && it->second == variant) {
      m_exclusiveChoices.erase(it);
      m_enabledFeatures.erase(group);
    }
    m_enabledFeatures.erase(featureName);
    m_disabledFeatures.insert(featureName);
    return;
  }
  m_enabledFeatures.erase(featureName);
  m_disabledFeatures.insert(featureName);
}

llvm::Error
StrideEnvironment::setFeatures(const std::vector<std::string> &features) {
  for (const auto &f : features) {
    if (f.empty())
      continue;
    if (f.rfind("--no-", 0) == 0) {
      disableFeature(f.substr(5));
    } else if (f.rfind("!", 0) == 0) {
      disableFeature(f.substr(1));
    } else {
      if (auto err = enableFeature(f)) {
        return err;
      }
    }
  }
  return llvm::Error::success();
}

void StrideEnvironment::clearFeatures() {
  m_enabledFeatures.clear();
  m_disabledFeatures.clear();
  m_exclusiveChoices.clear();
  m_useDefaultFeatures = true;
}

bool StrideEnvironment::isFeatureEnabled(const std::string &featureName) const {
  if (m_disabledFeatures.count(featureName)) {
    return false;
  }
  if (m_enabledFeatures.count(featureName)) {
    return true;
  }
  auto pos = featureName.find("::");
  if (pos != std::string::npos) {
    std::string group = featureName.substr(0, pos);
    std::string variant = featureName.substr(pos + 2);
    auto it = m_exclusiveChoices.find(group);
    if (it != m_exclusiveChoices.end()) {
      return it->second == variant;
    }
  } else {
    auto it = m_exclusiveChoices.find(featureName);
    if (it != m_exclusiveChoices.end()) {
      return true;
    }
  }
  return false;
}

std::string
StrideEnvironment::getActiveVariant(const std::string &group) const {
  auto it = m_exclusiveChoices.find(group);
  if (it != m_exclusiveChoices.end()) {
    return it->second;
  }
  return "";
}
