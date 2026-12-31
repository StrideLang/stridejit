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

#ifndef STRIDEENVIRONMENT_HPP
#define STRIDEENVIRONMENT_HPP

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "stride/parser/ast.h"
#include "stride/stridegen/clocktree.hpp"
#include "stride/stridegen/componentregistry.hpp"
#include "stride/stridegen/resourceresolver.hpp"
#include "stride/stridejit/hostinterface.hpp"
#include "stride/stridejit/hostfunction.hpp"
#include "stride/stridejit/stride_domain_table.h"
#include "stride/stridejit/statelayout.hpp"
#include "stride/stridejit/statemachine.hpp"
#include "stride/stridejit/stridecompiler.hpp"
#include "stride/utils/cachemanager.h"
#include "stride/utils/logger.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/ExecutionEngine/Orc/Shared/ExecutorAddress.h"

// llvm forward declarations
namespace llvm {
class Value;
class TargetMachine;
}; // namespace llvm

#include "llvm/ExecutionEngine/Orc/LLJIT.h"
#include "llvm/ExecutionEngine/Orc/ThreadSafeModule.h"

namespace strd {
struct StrideExternalVariable {
  std::string name;
  llvm::Type *type;
};

struct FunctionArgInfo {
  enum class Role { Output, Input, Property, State, External, MemberAccess };

  std::string name;
  Role role{Role::Input};
  DataType type{DataType::INT32};
  std::string typeName;
  llvm::Type *llvmType{nullptr};
  bool isPointer{true};
  std::string sizeProperty; // Mane of size port property if dynamic size array
  size_t elementSize{0};
  size_t count{1};
  size_t totalBytes{0};

  // Returns true if this argument is an array.
  // Static size arrays have count > 1.
  // Undetermined dynamic size arrays have count == 0.
  bool isArray() const { return count != 1; }

  // Returns the static size of the array.
  // If the array has an undetermined size (dynamic), this returns 0.
  size_t getArraySize() const { return count; }

  int32_t propertyValue{0};
};

class InvokerParameterList {
public:
  InvokerParameterList() = default;
  explicit InvokerParameterList(std::vector<FunctionArgInfo> args);

  bool setArg(size_t index, void *ptr);
  bool setArg(const std::string &name, void *ptr);
  bool setState(void *statePtr);
  bool setProperty(const std::string &name, int32_t value);
  bool setArrayArg(const std::string &name, void *ptr, size_t size);

  void *getArg(size_t index) const;
  void *getArg(const std::string &name) const;

  size_t size() const { return m_args.size(); }
  bool isComplete() const;
  void **data() { return m_args.data(); }
  const void *const *data() const { return m_args.data(); }
  const std::vector<FunctionArgInfo> &getArgInfos() const { return m_argInfos; }
  const FunctionArgInfo *getArgInfo(size_t index) const;
  const FunctionArgInfo *getArgInfo(const std::string &name) const;

private:
  std::vector<void *> m_args;
  std::vector<FunctionArgInfo> m_argInfos;
  std::unordered_map<std::string, size_t> m_nameToIndex;
};

enum class BuildType { Debug, Release, RelWithDebInfo, MinSizeRel };
enum class DebugInfoLevel { None, LineTablesOnly, Full };

class StrideEnvironment {
public:
  using BuildType = strd::BuildType;
  using DebugInfoLevel = strd::DebugInfoLevel;

  StrideEnvironment(std::string strideroot = std::string());

  // Include paths
  void addIncludePath(const std::string &path) {
    m_includePaths.push_back(path);
  }
  void setIncludePaths(const std::vector<std::string> &paths) {
    m_includePaths = paths;
  }
  const std::vector<std::string> &getIncludePaths() const {
    return m_includePaths;
  }

  // AST Caching Controls (.strdcache)
  void enableCaching(bool enabled) {
    CacheManager::instance().setEnabled(enabled);
  }
  bool isCachingEnabled() const {
    return CacheManager::instance().isEnabled();
  }
  void setCacheDirectory(const std::string &dirPath) {
    CacheManager::instance().setCacheDirectory(dirPath);
  }
  std::string getCacheDirectory() const {
    return CacheManager::instance().getCacheDirectory().generic_string();
  }
  void clearCache(const std::string &sourceOrCacheDir = "") {
    if (sourceOrCacheDir.empty()) {
      CacheManager::instance().clearCache();
    } else {
      CacheManager::instance().clearCache(sourceOrCacheDir);
    }
  }
  CacheStats getCacheStats() const {
    return CacheManager::instance().getStats();
  }
  void resetCacheStats() { CacheManager::instance().resetStats(); }

  void enableObjectCaching(bool enabled) { m_cacheObjectCode = enabled; }
  bool isObjectCachingEnabled() const { return m_cacheObjectCode; }
  void enableBitcodeCaching(bool enabled) { m_cacheBitcode = enabled; }
  bool isBitcodeCachingEnabled() const { return m_cacheBitcode; }
  void enableDebugInfo(bool enabled = true) {
    m_debugInfo = enabled;
    mStrideEnv.setDebugInfoEnabled(enabled);
  }
  bool isDebugInfoEnabled() const { return m_debugInfo; }
  void setBuildType(BuildType type) {
    m_buildType = type;
    switch (type) {
    case BuildType::Debug:
      enableDebugInfo(true);
      m_debugInfoLevel = DebugInfoLevel::Full;
      m_optimizationLevel = 0;
      m_optimizeCode = false;
      break;
    case BuildType::RelWithDebInfo:
      enableDebugInfo(true);
      m_debugInfoLevel = DebugInfoLevel::LineTablesOnly;
      m_optimizationLevel = 2;
      m_optimizeCode = true;
      break;
    case BuildType::Release:
      enableDebugInfo(false);
      m_debugInfoLevel = DebugInfoLevel::None;
      m_optimizationLevel = 3;
      m_optimizeCode = true;
      break;
    case BuildType::MinSizeRel:
      enableDebugInfo(false);
      m_debugInfoLevel = DebugInfoLevel::None;
      m_optimizationLevel = 2;
      m_optimizeCode = true;
      break;
    }
  }
  BuildType getBuildType() const { return m_buildType; }

  void setDebugInfoLevel(DebugInfoLevel level) {
    m_debugInfoLevel = level;
    enableDebugInfo(level != DebugInfoLevel::None);
  }
  DebugInfoLevel getDebugInfoLevel() const { return m_debugInfoLevel; }

  // Feature Toggle API
  llvm::Error enableFeature(const std::string &featureName);
  void unsetFeature(const std::string &featureName);
  void unsetFeatureChoice(const std::string &group);
  void disableFeature(const std::string &featureName);
  llvm::Error setFeatureChoice(const std::string &group,
                               const std::string &variant);
  llvm::Error setFeatures(const std::vector<std::string> &features);
  void clearFeatures();

  void setUseDefaultFeatures(bool enable) { m_useDefaultFeatures = enable; }
  bool usesDefaultFeatures() const { return m_useDefaultFeatures; }

  bool isFeatureEnabled(const std::string &featureName) const;
  std::string getActiveVariant(const std::string &group) const;
  const std::set<std::string> &getEnabledFeatures() const {
    return m_enabledFeatures;
  }
  const std::set<std::string> &getDisabledFeatures() const {
    return m_disabledFeatures;
  }
  const std::map<std::string, std::string> &getExclusiveChoices() const {
    return m_exclusiveChoices;
  }

  void setOptimizationLevel(int level) {
    m_optimizationLevel = level;
    m_optimizeCode = (level > 0);
  }
  int getOptimizationLevel() const { return m_optimizationLevel; }
  void setPrimarySourcePath(const std::string &path) { m_primarySourcePath = path; }
  // Target triple/CPU/features used during IR generation (DataLayout) and AOT emission.
  void setTarget(const std::string &targetTriple, const std::string &cpu = "",
                 const std::string &features = "") {
    m_targetTriple = targetTriple;
    m_targetCPU = cpu;
    m_targetFeatures = features;
  }
  void setSystemOverride(const std::string &systemName) { m_systemOverride = systemName; }
  void setBoardOverride(const std::string &boardName) {
    m_boardOverride = boardName;
  }
  // The target core's cache line in bytes (the core's cacheLine property),
  // 0 for a core without a data cache. Each domain's state starts on a
  // cache line and is padded to a whole number of them, so two domains run
  // by different cores or threads never share one (false sharing). When not
  // set: 64 for the host JIT, 0 for any other target.
  void setCacheLine(unsigned bytes) { m_cacheLine = bytes; }
  // Strict: generateIr fails when a String write can be cut off or its size
  // cannot be bounded when compiling (otherwise those are warnings and the
  // write reports status Truncated at run time).
  void setStrict(bool strict) { mStrideEnv.strict = strict; }
  bool isStrict() const { return mStrideEnv.strict; }
  // Validate: after resolving, run CodeValidator over the program and fail
  // on its errors (domain resources, rates, sizes, unknown properties...).
  // On by default, for the JIT as for stride compile/build: the code
  // generators compile past some of these (a missing reset trigger is
  // dropped), so an unvalidated program can build and not do what it says.
  // Only stride's --no-validate turns it off.
  void setValidate(bool validate) { m_validate = validate; }
  bool isValidating() const { return m_validate; }
  // BoundsCheck: emit runtime bounds checks for dynamic array accesses
  // (returning 0/off on OOB reads, skipping OOB writes, and setting
  // STRIDE_STATUS_OUT_OF_RANGE). On by default; --no-bounds-check turns it off.
  void setBoundsCheck(bool enabled) { mStrideEnv.boundsCheck = enabled; }
  bool isBoundsChecking() const { return mStrideEnv.boundsCheck; }
  // Adds the functions a C host calls (hostinterface.hpp) to the module. Set
  // it, and the target, before generateIr when the object goes with the
  // header of generateCHeaderString: without it that header does not link.
  void setHostInterface(bool enabled) { m_hostInterface = enabled; }
  bool hostInterface() const { return m_hostInterface; }
  // The resolved trees generateIr compiled, in the order given
  const std::vector<ASTNode> &trees() const { return m_trees; }
  unsigned getCacheLine() const {
    if (m_cacheLine) {
      return *m_cacheLine;
    }
    return m_targetTriple.empty() ? 64u : 0u;
  }
  // Alignment and size of a domain's state block: the struct's own
  // alignment and size, raised to the cache line when there is one.
  size_t getStateAlignment(const std::string &funcName) const;
  size_t getStateAllocSize(const std::string &funcName) const;
  // Emits global `__stride_<Domain>_state` zero-initialized byte arrays for each
  // stateful domain in the module so C runtimes (e.g. AVR) can pass them directly.
  void emitDomainStateBuffers();
  // Emits __stride_clocks_start() (clockstart.hpp) for firmware whose
  // hardware has a clockSequence: the start-up operations of
  // planClockStart, at the core's registerBits. Call it before
  // emitObjectFile. False, with error set, when they can't be emitted.
  bool emitClockStart(const std::vector<ClockOperation> &operations,
                      unsigned registerBits, std::string &error);

  // A domain a host or driver runs (an entry of the domain table, see
  // stride_domain_table.h): its functions take at most the state block.
  // Subdomains their parent's process calls are not listed.
  struct ProgramDomain {
    std::string name;
    std::string parent;  // empty at the top
    std::string driver;  // empty: the host steps it
    double rate{-1.0};   // -1 one-shot, 0 continuous, NaN no rate
    std::string rateSetting; // a runtime rate's resourceConfiguration
    // The domain whose rate variable rateSetting writes: this one, or a
    // subdomain it runs in a loop (an audio block domain's sample domain)
    std::string rateDomain;
    double rateDefault{0.0};
    int execution{0};    // _DomainExecution
    uint64_t stateSize{0};
    uint64_t stateAlign{1};
    bool hasLoad{false};
    bool hasInit{false};
    bool hasReset{false};
    bool hasProcess{false};
    bool hasStop{false};
    // Runtime settings a domainSettings gives a value, its own and those of
    // the subdomains its process runs: name, value
    std::vector<std::pair<std::string, double>> settings;
  };
  // After generateIr
  std::vector<ProgramDomain> programDomains() const;
  // Adds stride_program_domains and stride_program_domain_count to the
  // module (stride_domain_table.h). After generateIr, before compileInMemory
  // or emitObjectFile. Calling it again does nothing.
  bool emitDomainTable();
  // The JIT's table, after emitDomainTable and compileInMemory; nullptr when
  // the program has none. count receives its number of entries.
  const StrideDomainInfo *domainTable(uint32_t *count = nullptr);
  // What the program uses of its framework (active domains, their drivers,
  // native libraries, runtime sources and runtime settings), after
  // generateIr. See ResourceResolver.
  ResourcePlan resourcePlan() const;
  // What a builder or runtime needs to know about the program, as JSON:
  // target, domains (as in the table) with their runtime settings, drivers,
  // native libraries, runtime sources, and the platform functions it calls.
  std::string programManifest() const;
  // Whether constants filled by streams are filled while compiling (the
  // default) or by their streams at load time
  void setConstantEvaluation(bool enabled) { m_evaluateConstants = enabled; }
  bool isConstantEvaluationEnabled() const { return m_evaluateConstants; }
  const std::string &getPrimarySourcePath() const { return m_primarySourcePath; }
  std::string getJitObjectTag() const;
  std::string getPreparedAstCacheTag() const;

  // IR generator
  bool generateIr(std::string path, bool emitAllFunctions = false);
  bool generateIr(const std::vector<std::string> &paths,
                  bool emitAllFunctions = false);
  bool generateIr(strd::ASTNode root, bool emitAllFunctions = false);
  bool generateAllRootFunctions(strd::ASTNode root);

  // Standalone function generator
  bool generateStandaloneFunction(std::string funcName, ScopeStack &scope,
                                  ASTNode tree = nullptr);

  // State struct management
  void *allocateState(const std::string &funcName);
  std::shared_ptr<void> allocateSharedState(const std::string &funcName);
  void deallocateState(void *statePtr);
  bool hasState(const std::string &funcName) const;
  size_t getStateSize(const std::string &funcName) const;

  // A field of a state struct. Domain signals and switches have their
  // declared names; internal fields (state machine variables, phases) have
  // names that start with "__".
  struct StateField {
    enum class Kind { Switch, Integer, Real, String, Other };
    std::string name;
    Kind kind{Kind::Other};
    size_t offset{0};
    size_t count{1};       // Elements, 1 for a scalar
    size_t elementSize{0}; // Bytes per element
    // A String's characters, in the state itself: element i's characters
    // start at charsOffset + i * capacity, and its length is the view's
    // length (at offset + i * elementSize, after the pointer). capacity is 0
    // for a String without its own buffer (e.g. a constant).
    size_t charsOffset{0};
    size_t capacity{0};
  };
  // The fields of a function's or domain's state struct, in struct order
  std::vector<StateField> getStateFields(const std::string &funcName) const;
  // The layout of a domain's state block for the target it was compiled
  // for: enough to read its variables from raw bytes without the JIT (see
  // statelayout.hpp). Empty fields when the domain has no state.
  StateLayout getStateLayout(const std::string &domain) const;
  // The layouts of every domain that has state.
  std::vector<StateLayout> getStateLayouts() const;
  // Every domain's state layout plus the variables kept in globals of their
  // own, for the target the program was compiled for.
  ProgramLayout getProgramLayout() const;

  // A state block holds pointers into itself: each String points at its own
  // characters. After the block's bytes are copied to another address,
  // relocateState points the Strings at `state` that pointed into the block
  // at `from` at the same place in `state`; Strings pointing elsewhere (a
  // literal) are left alone. copyState copies and relocates.
  void relocateState(void *state, const void *from,
                     const std::string &domain) const;
  void copyState(void *destination, const void *source,
                 const std::string &domain) const;

  // A failed runtime call logged by a debug build: its status code
  // (stride_status.h) and the location of the statement that made it (for
  // a call inside a module, the location of the module's call).
  struct StatusEvent {
    uint8_t code{0};
    uint32_t line{0};
    uint16_t column{0};
  };
  // The domain's logged failures, oldest first. A debug build keeps the last
  // StrideCompiler::kStatusLogSize of them; *total (when given) is how many
  // there were in all. Empty when the domain keeps no log.
  std::vector<StatusEvent> getStatusLog(const void *statePtr,
                                        const std::string &domain,
                                        uint32_t *total = nullptr) const;

  // Dynamic state variable access by name or pattern
  template <typename T>
  std::optional<T> getStateVar(const void *statePtr, const std::string &varName,
                               std::optional<int> index = std::nullopt,
                               const std::string &domainName = "") const;

  std::optional<int32_t> getStateVar(const void *statePtr,
                                     const std::string &varName,
                                     std::optional<int> index = std::nullopt,
                                     const std::string &domainName = "") const {
    return getStateVar<int32_t>(statePtr, varName, index, domainName);
  }
  template <typename T>
  bool setStateVar(void *statePtr, const std::string &varName, T value,
                   std::optional<int> index = std::nullopt,
                   const std::string &domainName = "");

  // Functional state machine accessors (no hardcoded string mangling required)
  // Where a state machine's field (an Int32) is in the domain's state block:
  // the field getActiveStateId reads and requestTransition writes. Callers
  // that ask every step can look it up once and read it directly. Empty when
  // the domain has no such field.
  std::optional<size_t>
  stateMachineFieldOffset(StateMachineField field,
                          const std::string &smName = "",
                          const std::string &domainName = "") const;
  std::optional<int32_t>
  getActiveStateId(const void *statePtr, const std::string &smName = "",
                   const std::string &domainName = "") const;
  std::optional<int32_t>
  getActiveStateId(const std::shared_ptr<void> &statePtr,
                   const std::string &smName = "",
                   const std::string &domainName = "") const;

  bool requestTransition(void *statePtr, int32_t transitionId,
                         const std::string &smName = "",
                         const std::string &domainName = "",
                         std::optional<int32_t> transitionArg = std::nullopt);
  bool requestTransition(const std::shared_ptr<void> &statePtr,
                         int32_t transitionId, const std::string &smName = "",
                         const std::string &domainName = "",
                         std::optional<int32_t> transitionArg = std::nullopt);

  std::optional<int32_t>
  getTransitionRequestId(const void *statePtr, const std::string &smName = "",
                         const std::string &domainName = "") const;
  std::optional<int32_t>
  getTransitionRequestId(const std::shared_ptr<void> &statePtr,
                         const std::string &smName = "",
                         const std::string &domainName = "") const;

  std::optional<int32_t>
  getHistoryStateId(const void *statePtr, const std::string &stateName = "",
                    const std::string &smName = "",
                    const std::string &domainName = "") const;
  std::optional<int32_t> getHistoryStateId(
      const std::shared_ptr<void> &statePtr, const std::string &stateName = "",
      const std::string &smName = "", const std::string &domainName = "") const;

  std::optional<int32_t> getStateId(const std::string &stateName,
                                    const std::string &smName = "",
                                    const std::string &domainName = "") const;
  std::optional<int32_t>
  getTransitionId(const std::string &transitionName,
                  const std::string &smName = "",
                  const std::string &domainName = "",
                  const std::string &stateName = "") const;
  std::optional<int32_t> getTransitionIdForState(
      const std::string &transitionName, const std::string &stateName,
      const std::string &smName = "", const std::string &domainName = "") const;

  const std::vector<StrideCompiler::StateMachineInfo> &
  getStateMachineInfos() const {
    return mStrideEnv.stateMachineInfos;
  }

  // Programmatic function inspection and dynamic invocation
  std::vector<FunctionArgInfo>
  getFunctionArgs(const std::string &funcName) const;

  // Conversions in the loaded code that can lose data or change values, as
  // LossyConversion warnings. See CodeValidator::findLossyConversions().
  std::vector<LangError> getConversionWarnings() const;
  size_t getFunctionArgCount(const std::string &funcName) const;
  std::optional<FunctionArgInfo> getFunctionArg(const std::string &funcName,
                                                size_t index) const;
  std::optional<FunctionArgInfo>
  getFunctionArg(const std::string &funcName, const std::string &argName) const;
  int getFunctionArgIndex(const std::string &funcName,
                          const std::string &argName) const;

  InvokerParameterList
  createInvokerParamList(const std::string &funcName) const;
  int32_t invoke(const std::string &funcName, void **args);
  int32_t invoke(const std::string &funcName, InvokerParameterList &params);
  int32_t stepTick(const std::string &domainOrFuncName, void *statePtr = nullptr,
                   const std::vector<void *> &inOutArgs = {});
  bool isDirectApiCallable(const std::string &funcName,
                           std::string *reason = nullptr) const;

  bool prepareTree(ASTNode tree);

  // JIT
  void initializeJIT();
  // Fails, before linking, when a registered host function's C++ type
  // differs from what the program declares for it (hostfunction.hpp).
  bool compileInMemory();

  // A C function the program's platformModules call, with the C++ type it
  // was compiled with: compileInMemory checks the program's declaration of
  // it against that type, and binds the symbol (it need not be exported
  // from the executable).
  template <typename R, typename... A>
  void registerHostFunction(const std::string &name, R (*fn)(A...)) {
    m_hostFunctions[name] = {reinterpret_cast<void *>(fn),
                             HostFunctionSignature::of(fn)};
  }
  const std::map<std::string, HostFunction> &hostFunctions() const {
    return m_hostFunctions;
  }
  // The external functions the last compileInMemory called that were not
  // registered (found in the process or a component library), so their
  // types were not checked.
  const std::vector<std::string> &uncheckedHostFunctions() const {
    return m_uncheckedHostFunctions;
  }
  // For untrusted programs: compileInMemory links only the registered host
  // functions and the few C library functions generated code calls (memcpy,
  // libm), not any other symbol of the process. Any other external function
  // is a compile error, or an unresolved symbol when linking a cached object.
  void setHostFunctionsOnly(bool only) { m_hostFunctionsOnly = only; }
  bool hostFunctionsOnly() const { return m_hostFunctionsOnly; }
  bool compileObjectToDisk(std::string path);

  // Ahead-Of-Time (AOT) Object & C Header Emission
  bool emitObjectFile(const std::string &outputPath,
                      const std::string &targetTriple = "",
                      const std::string &cpu = "",
                      const std::string &features = "",
                      const std::string &relocModel = "",
                      const std::string &codeModel = "");

  bool emitCHeader(const std::string &outputPath,
                   const std::string &domainName = "") const;
  // The C prototypes of the platform functions the program calls, as a
  // header fragment, after generateIr. A target's C runtime is compiled with
  // it, so a C function whose signature differs from the platformModule's
  // declaration is a compile error ("conflicting types"). Functions with a
  // String, status or list argument are left out.
  std::string platformPrototypes() const;
  std::string generateCHeaderString(const std::string &domainName = "") const;

  StrideCompiler mStrideEnv;
  std::unique_ptr<llvm::orc::LLJIT> JIT;
  llvm::orc::ThreadSafeContext TSCtx;

  llvm::Expected<llvm::orc::ExecutorAddr> getFunction(std::string);
  template <typename T> T *getGlobal(std::string varName);

  /// Load a component's native shared library into an isolated per-component
  /// JITDylib, exposing only `allowedSymbols` (from its platformModules).
  bool loadComponentLibrary(const std::string &componentName,
                            const std::string &libPath,
                            const std::vector<std::string> &allowedSymbols,
                            std::string &err);

  void setAllowNative(bool allow) { m_allowNative = allow; }
  bool allowNative() const { return m_allowNative; }
  void setAllowSystemLibs(bool allow) { m_allowSystemLibs = allow; }
  bool allowSystemLibs() const { return m_allowSystemLibs; }
  void setAllowedSystemLibs(const std::vector<std::string> &libs) {
    m_allowedSystemLibs = libs;
  }
  void setDenyWarnings(bool deny) { m_denyWarnings = deny; }
  bool denyWarnings() const { return m_denyWarnings; }
  void setComponentDiscoveryOptions(const ComponentDiscoveryOptions &opts) {
    m_componentOpts = opts;
  }
  const ComponentDiscoveryOptions &componentDiscoveryOptions() const {
    return m_componentOpts;
  }
  const std::vector<ComponentManifest> &activeComponents() const {
    return m_activeComponents;
  }

private:
  mutable std::optional<llvm::DataLayout> m_dataLayout;
  const llvm::DataLayout *getDataLayout() const;
  // The machine the module is compiled for: the target set with
  // setTarget(), or the host. nullptr when neither can be created.
  std::unique_ptr<llvm::TargetMachine> createTargetMachine() const;
  void optimizeModule();
  // Serializes every StateStructInfo::defaultConstant into defaultBytes while
  // the LLVM module is still intact. Must run before optimization (GlobalDCE
  // can destroy string-literal globals, and with them any constant referencing
  // them) and before the module is handed to the JIT.
  void snapshotStateDefaults();
  bool loadLibrary(const char *libName, std::string &err);
  bool generateCompiledObject(std::string path, std::string TargetTriple);
  // Constants are values known while compiling, like C++'s constexpr. A
  // constant declared without a value and filled by a stream (at the top
  // level or in a domain's onLoad) is filled here: the streams are compiled
  // on their own in a separate JIT and run, the results become the
  // constants' value lists, and the streams are removed. Reads of those
  // constants with a known index are then folded. Streams that cannot be
  // evaluated are left to run at load time.
  // Fills constants while compiling and checks the compileChecks; false when
  // a check fails or can't be checked while compiling
  bool evaluateConstantFills(ASTNode root);

  // The platformlib members whose platformModule signatures the program is
  // compiled against. They come from the framework of the program's system
  // (`use AVR version 1.0`) when its _frameworkDescription says
  // `codegen: Codegen::Llvm`, followed by the LLVM frameworks it inherits from; a
  // platformModule name a framework declares hides the inherited overloads
  // of that name. Any other framework, or no system at all, gives the JIT
  // framework.
  std::vector<ASTNode> frameworkPlatformMembers(const ASTNode &tree) const;
  // The Desktop framework's platformlib members. Constant fills always run on the
  // host, so they use these whatever the target.
  std::vector<ASTNode> hostPlatformMembers() const;
  // Declares the platformModules among `members` in `frameworkScope`.
  // Overloads share a name, so all of them are declared.
  static void declarePlatformModules(const std::vector<ASTNode> &members,
                                     std::vector<ASTNode> &frameworkScope,
                                     StrideCompiler &state);

  // Configuration
  std::string m_strideRoot;
  std::string m_primarySourcePath;
  std::string m_targetTriple;
  std::optional<unsigned> m_cacheLine;
  std::string m_targetCPU;
  std::string m_targetFeatures;
  std::string m_systemOverride;
  std::string m_boardOverride;
  std::vector<std::string> m_includePaths;
  std::vector<ASTNode> m_trees;
  bool m_optimizeCode{true};
  bool m_validate{true};
  bool m_moduleOptimized{false};
  bool m_hostInterface{false};
  // The domains with functions in the module (only domainName when given)
  std::vector<HostDomain> hostDomains(const std::string &domainName) const;
  bool emitHostInterface();
  bool m_cacheObjectCode{true};
  bool m_cacheBitcode{true};
  bool m_debugInfo{false};
  bool m_evaluateConstants{true};
  BuildType m_buildType{BuildType::Release};
  DebugInfoLevel m_debugInfoLevel{DebugInfoLevel::None};
  int m_optimizationLevel{2};

  // Features
  std::set<std::string> m_enabledFeatures;
  std::set<std::string> m_disabledFeatures;
  std::map<std::string, std::string> m_exclusiveChoices;
  bool m_useDefaultFeatures{true};
  bool m_allowNative{false};
  bool m_allowSystemLibs{false};
  std::vector<std::string> m_allowedSystemLibs;
  bool m_denyWarnings{false};
  ComponentDiscoveryOptions m_componentOpts;
  std::vector<ComponentManifest> m_activeComponents;
  std::map<std::string, std::vector<std::string>> m_componentSymbols;

  // C functions callable from JIT'd code, by symbol
  std::map<std::string, HostFunction> m_hostFunctions;
  std::vector<std::string> m_uncheckedHostFunctions;
  bool m_hostFunctionsOnly{false};
  void registerBuiltinHostFunctions();
  // Compares the module's external declarations with m_hostFunctions and
  // reports each mismatch; fills m_uncheckedHostFunctions
  bool checkHostFunctions(const llvm::Module &module);
};

template <typename T> T *StrideEnvironment::getGlobal(std::string varName) {
  auto Symbol = JIT->lookup(varName);

  if (Symbol) {
    T *host_ptr = nullptr;
    try {
#if LLVM_VERSION_MAJOR >= 15
      host_ptr = Symbol->toPtr<T *>();
#else
      host_ptr = llvm::orc::ExecutorAddr(Symbol->getAddress()).toPtr<T *>();
#endif
    } catch (...) {
      // std::cerr << "Can't cast variable to type" << std::endl;
    }
    return host_ptr;
  } else {
    auto err = Symbol.takeError();
    LOG_ERROR() << "Global variable not found: " << varName
                << ". Error: " << llvm::toString(std::move(err)) << std::endl;
  }
  return nullptr;
}

} // namespace strd

#endif // STRIDEENVIRONMENT_HPP
