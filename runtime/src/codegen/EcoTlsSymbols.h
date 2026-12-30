//===- EcoTlsSymbols.h - The thread-local words compiled code uses --------===//
//
// The code generator and the JIT must agree on the symbol names of two thread-local variables of the runtime,
// and this header gives them those names. Compiled code can access the two variables directly, where it would
// otherwise call a runtime function.
//
// One variable is for allocating in the nursery, the part of the heap where most objects are created. The
// other is for the shadow root stack, on which compiled code records its argument arrays so that the collector
// can find the heap references in them. The backend declares both with the initial-exec TLS model. In an x86-64
// ELF object, that model reaches a variable by its offset from the thread pointer.
//
// The runtime defines the variables with C linkage, `eco_tl_bump_state` in `Allocator.cpp` and
// `eco_tl_root_sp` in `RootSet.cpp`. The strings here must be spelled as those definitions are, and the C++
// compiler does not check that they are.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TLS_SYMBOLS_H
#define ECO_TLS_SYMBOLS_H

#include <array>

namespace eco {

/// The symbol name of the variable that holds the address of the calling thread's nursery bump state: the
/// pointer to the next free byte, which inline allocation advances, and the limit it may advance to. The
/// variable is null until the thread is first given a heap, and again after the thread gives its heap up.
inline constexpr const char *kTlsBumpStateName = "eco_tl_bump_state";
/// The symbol name of the variable that holds the calling thread's shadow root-stack cursor, a pointer just past
/// the newest record. It too is null until the thread is first given a heap.
inline constexpr const char *kTlsRootSpName = "eco_tl_root_sp";
/// The names of the thread-local variables that a JIT object may refer to. The JIT's check of x86-64 ELF objects
/// (`EcoJitTls.h`) refuses a reference to any other thread-local symbol, and refuses these too when the engine
/// has no thread-pointer offsets for them.
///
/// Adding a name here is not enough to make a variable usable from JIT code. The engine must also know the
/// variable's thread-pointer offset (see `jit::HostTlsOffsets`) and define the symbol with that value.
inline constexpr std::array<const char *, 2> kInlineTlsSymbols = {kTlsBumpStateName,
                                                                   kTlsRootSpName};

} // namespace eco

#endif // ECO_TLS_SYMBOLS_H
