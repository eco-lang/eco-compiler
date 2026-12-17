// The JIT symbol table: every name JIT-compiled eco code may call from outside its own module, with
// its address in this process (plans/eco-run-jit-03-symbol-table.md). Plain C++, no LLVM types, so
// any host that links `EcoJitSymbols` can read it.
//
// The table has three groups, and no name is in two of them: the archive symbols (generated at build
// time from the runtime and kernel archives), the libcalls LLVM's code generator emits on its own,
// and the lazy engine's own entry points. `eco::registerRuntimeSymbols` defines all three in a JIT.
#pragma once

#include <cstddef>

namespace eco::jit {

// One name JIT code may call, and its address in this process.
struct SymbolEntry {
    const char *name;     // the C name, without any platform prefix
    const void *address;
};

// Every archive symbol of the runtime and kernel archives (generated: EcoJitArchiveSymbols.cpp,
// by cmake/EcoGenJitSymbols.cmake).
extern const SymbolEntry kArchiveSymbols[];
extern const std::size_t kArchiveSymbolCount;

// The libcalls LLVM's code generator may emit (JitLibcSymbols.cpp).
extern const SymbolEntry kLibcSymbols[];
extern const std::size_t kLibcSymbolCount;

// The lazy engine's own symbols (plans/eco-run-jit-05-lazy-engine.md): eco_jit_resolve and the
// resolver entry __eco_jit_resolver. Defined in runtime/src/jit/JitEngineSymbols.cpp, compiled
// beside RuntimeSymbols.cpp into every JIT host, not into EcoJitSymbols.
extern const SymbolEntry kEngineSymbols[];
extern const std::size_t kEngineSymbolCount;

} // namespace eco::jit
