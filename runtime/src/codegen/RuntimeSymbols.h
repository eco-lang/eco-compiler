//===- RuntimeSymbols.h - JIT Symbol Registration for Eco Runtime ---------===//
//
// Code compiled by a JIT calls functions and reads variables of the running process by name, such as the runtime's
// entry points and the kernel functions. `eco::EcoJIT` does not search the process for a name, so this component gives
// the engine their addresses.
//
// The names and addresses come from the three arrays of `JitSymbolTable.h`, together called the JIT symbol table here:
// the archive symbols, the libcalls and the engine symbols, which are functions of the lazy engine and not of
// `EcoJIT`. Each entry becomes an absolute symbol, which is a name with a fixed address and no code or data for the
// engine to link. The address is that of the function or variable in this process.
//
// This component adds no name that is in none of the arrays, even if the process has a function of that name. A marker
// such as `__eco_alloc_inline`, a call that the backend replaces with inline code, is left out of the table on
// purpose. The backend stops with a fatal error if a use of `__eco_alloc_inline` survives its expansion, and without
// an entry here such a call would have no address to go to.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_RUNTIME_SYMBOLS_H
#define ECO_RUNTIME_SYMBOLS_H

#include "llvm/Support/Error.h"

#include <string>
#include <vector>

namespace eco {
class EcoJIT;

//===----------------------------------------------------------------------===//
// Symbol Registration
//===----------------------------------------------------------------------===//

/// Defines every name of the JIT symbol table in `engine`, at its address in this process. If `EcoJITOptions::hostTls`
/// was set, the engine also defines, during the call, the names of the two thread-local variables of the runtime that
/// compiled code may access directly.
///
/// Call it once for each engine. It must return before the engine links an object that uses a name it defines, and
/// before `EcoJIT::expectExternalNames` or `EcoJIT::checkUnitSymbols` is called, on any thread, because those two check
/// names against the table that this call gives the engine. This function does not itself look for names that the table
/// lacks. Returns an error if the engine already defines one of the names, as it does on a second call.
llvm::Error registerRuntimeSymbols(eco::EcoJIT &engine);

/// Returns every name in the JIT symbol table, as written in C: the archive symbols, then the libcalls, then the
/// engine symbols.
///
/// Names are not checked for repeats: one that the table held twice would appear twice.
std::vector<std::string> runtimeSymbolNames();

} // namespace eco

#endif // ECO_RUNTIME_SYMBOLS_H
