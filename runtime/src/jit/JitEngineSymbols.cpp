// The build generates the archive symbols of the JIT symbol table from the static libraries of the runtime and the
// kernels. The lazy engine is in none of them, so the two functions it adds to the table, `eco_jit_resolve` and
// `__eco_jit_resolver`, are listed here by hand.
//
// The code that Eco generates does not refer to either function by name. A lazy entry, the code that a function's
// public address leads to until the function's compiled body is installed, jumps to `__eco_jit_resolver` through an
// address that the stub block holds (`EcoStubBlock.h`). The names are listed so that they resolve like any other in
// the table, and so that a tool that reads it can name the two functions, as the crash report does for a stack frame.
//
// This file takes the addresses of both functions, so a program that links it must link `EcoJitResolver.cpp` too.
// The library `EcoJitSymbols` leaves this file out, and does not itself refer to the resolver.
#include "../codegen/JitSymbolTable.h"
#include "EcoJitResolver.h"

#include <iterator>

namespace eco::jit {

const SymbolEntry kEngineSymbols[] = {
    {"eco_jit_resolve", reinterpret_cast<const void *>(&eco_jit_resolve)},
    {"__eco_jit_resolver", reinterpret_cast<const void *>(&__eco_jit_resolver)},
};
const std::size_t kEngineSymbolCount = std::size(kEngineSymbols);

} // namespace eco::jit
