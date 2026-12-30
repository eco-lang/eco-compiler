// Code compiled by a JIT refers to functions and variables of the running process by name, such as the runtime's
// entry points and the kernel functions. In an executable the linker resolves such names to addresses.
// `eco::EcoJIT` does not search the process for them, so this header declares a table of such names and their
// addresses.
//
// The table is three arrays of names with their addresses, divided by where the names come from. The archive
// symbols are read by the build from the runtime's and the kernels' static libraries. The libcalls are listed by
// hand: library functions that compiled code calls, mostly of the C and maths libraries. LLVM's code generator
// may call some of them on its own, such as `memcpy` for a copy, and Eco's lowering calls some by name, such as
// `atan2`. The engine symbols belong to the lazy engine, a JIT that can put off compiling a function until it is
// first called. Each name must appear only once in the three arrays together.
//
// The table is data only: `eco::registerRuntimeSymbols` defines its names in an `eco::EcoJIT`. The header uses
// no LLVM type, so a program can read the table without LLVM. The library `EcoJitSymbols` holds the first two
// arrays. The third is compiled separately, so a program that uses it must link its definition as well.
#pragma once

#include <cstddef>

namespace eco::jit {

/// A symbol that JIT-compiled code may refer to, with its address in this process.
///
/// In the arrays below neither pointer is null, and both stay valid for as long as the program or library that
/// contains the arrays is loaded.
struct SymbolEntry {
    const char *name;     ///< The name as written in C, without the underscore that some platforms put before it.
    const void *address;  ///< Where the function starts, or where the variable is stored.
};

/// Functions and variables from the runtime's and the kernels' static libraries, chosen by name.
///
/// `cmake/EcoGenJitSymbols.cmake` generates the definition, `EcoJitArchiveSymbols.cpp`, during the build. It takes
/// the global symbols whose names have one of the prefixes it lists, such as `eco_` or `Elm_Kernel_`. Thread-local
/// variables are left out, because each thread has its own copy and one address cannot stand for them all.
extern const SymbolEntry kArchiveSymbols[];
/// The number of entries in `kArchiveSymbols`.
extern const std::size_t kArchiveSymbolCount;

/// The libcalls, which are listed by hand in `JitLibcSymbols.cpp`. A few of the entries depend on the platform.
extern const SymbolEntry kLibcSymbols[];
/// The number of entries in `kLibcSymbols`.
extern const std::size_t kLibcSymbolCount;

/// The lazy engine's own functions, `eco_jit_resolve` and `__eco_jit_resolver`, which `EcoJitResolver.h`
/// describes. They are defined in `runtime/src/jit/JitEngineSymbols.cpp`, which is not part of `EcoJitSymbols`.
extern const SymbolEntry kEngineSymbols[];
/// The number of entries in `kEngineSymbols`.
extern const std::size_t kEngineSymbolCount;

} // namespace eco::jit
