#ifndef STRIDEJIT_HOSTINTERFACE_HPP
#define STRIDEJIT_HOSTINTERFACE_HPP

#include <string>
#include <vector>

#include "llvm/IR/DataLayout.h"

#include "stride/stridejit/stridecompiler.hpp"

namespace strd {

// The C interface of a program compiled ahead of time.
//
// The compiler's own domain functions take the domain's state block, and read
// the inputs from it and write the outputs to it. Board runtimes, the domain
// table and the JIT call those. A C host has no state block to give, so it
// gets a separate set of functions, which the generated header declares:
//
//   int32_t <Domain>_init(void);
//   int32_t <Domain>_reset(void);
//   int32_t <Domain>_process(<inputs>, <outputs>);
//
// They run one instance of the domain, whose state is in the object. The
// symbols they call carry a hash of the interface (hostSymbol), so a header
// that does not belong to the object fails to link, not when it runs.

// Codes the interface's functions return besides the domain's own status
// word (stride_status.h, the low byte).
constexpr int kHostNotInitialized = 0x100;
constexpr int kHostNullArgument = 0x200;

struct HostArgument {
  std::string name;
  std::string cType;     // of one element
  uint64_t elements{1};  // more than 1 for an array
  bool isArray{false};
  bool isOutput{false};
  llvm::Type *type{nullptr};
};

struct HostDomain {
  std::string name;
  std::vector<HostArgument> arguments; // inputs, then outputs
  bool hasLoad{false};
  bool hasInit{false};
  bool hasReset{false};
  bool hasProcess{false};
  // Why the domain cannot be called from C; empty when it can
  std::string unavailable;
};

class HostInterface {
public:
  // The interface of the domain declared by domainDecl (may be null)
  static HostDomain describe(const std::string &domain,
                             const std::shared_ptr<DeclarationNode> &domainDecl,
                             StrideCompiler &state);

  // The symbol of the function the object defines for suffix ("_process")
  static std::string hostSymbol(const HostDomain &domain,
                                const std::string &suffix);

  // Adds the domain's functions and its state to the module. Call it before
  // the module is optimized: the state's default value refers to globals the
  // optimizer may remove.
  // layout is the target's.
  static bool emit(const HostDomain &domain, const llvm::DataLayout &layout,
                   StrideCompiler &state);

  // The header text shared by all domains: compile-time checks and
  // stride_host_status_message()
  static std::string headerSupport(const std::vector<HostDomain> &domains);
  // The header text of one domain
  static std::string headerDomain(const HostDomain &domain);
};

} // namespace strd

#endif // STRIDEJIT_HOSTINTERFACE_HPP
