//===- EcoTlsSymbols.h - The thread-local words compiled code reads -------===//
//
// The two runtime thread-local words compiled code may reach by inline
// initial-exec TLS: the nursery bump state (HEAP_034) and the shadow
// root-stack cursor. The backend declares them under these names; the JIT's
// TLS rewrite (CGEN_104 JitHostTls, runtime/src/jit/EcoJitTls.h) accepts
// references to these names only.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TLS_SYMBOLS_H
#define ECO_TLS_SYMBOLS_H

#include <array>

namespace eco {

inline constexpr const char *kTlsBumpStateName = "eco_tl_bump_state";
inline constexpr const char *kTlsRootSpName = "eco_tl_root_sp";
inline constexpr std::array<const char *, 2> kInlineTlsSymbols = {kTlsBumpStateName,
                                                                   kTlsRootSpName};

} // namespace eco

#endif // ECO_TLS_SYMBOLS_H
