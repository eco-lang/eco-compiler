//===- RuntimeSymbols.h - JIT Symbol Registration for Eco Runtime ---------===//
//
// Code compiled by a JIT in this process calls the runtime and the Elm kernels by name, and this component
// tells the JIT where those functions are. The JIT hosts are `eco-run` (plans/eco-run-jit-07-host-binary.md),
// `ecoc -emit=jit` and `EcoRunner` (the `test` and `stress-test` harnesses).
//
// Lowered Eco code calls C functions it does not define: the runtime's entry points (`eco_*`), the fused Bytes
// encoder and decoder helpers (`elm_*`), the kernel and effect-manager functions (`Elm_Kernel_*`,
// `Eco_Kernel_*`, `Eco_System_*`, `Eco_Runtime_*`), and the libc and libm functions LLVM's code generator calls
// on its own. An executable built ahead of time gets their addresses from the static link. Under a JIT this
// component binds them: each name is defined in the engine as an absolute symbol at the address of the
// function linked into this process.
//
// The names are not written out by hand. They come from the JIT symbol table (`JitSymbolTable.h`): every
// symbol with one of those prefixes that the runtime and kernel archives define, generated at build time
// (`cmake/EcoGenJitSymbols.cmake`), plus the libcall list (`JitLibcSymbols.cpp`), plus the lazy engine's own
// group (`kEngineSymbols`). Nothing else is searched: `EcoJIT` never looks in the process. A module that calls
// a name outside the table fails in `registerRuntimeSymbols`, which names it
// (plans/eco-run-jit-03-symbol-table.md). The `__eco_alloc_inline` marker is left out on purpose: a call to it
// that survives the backend is a fatal backend error, and leaving it unmapped means one could never run even
// if it got past that.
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

// Defines in `engine` every name of the JIT symbol table, each at the address of its function in this
// process.
//
// Call it once per engine, before the code that calls these functions is compiled: `EcoJIT` compiles code
// when a symbol in it is first looked up, so the call must come before that lookup. Returns an error if a
// name is already defined (a second call, or a module that defines a runtime symbol's name). Returns an
// error that names them, and defines nothing, if the engine's module uses names that the table does not
// have (`EcoJIT`'s pre-check).
llvm::Error registerRuntimeSymbols(eco::EcoJIT &engine);

// Returns every name `registerRuntimeSymbols` defines, unmangled: the generated archive table, then the
// libcall list, then the lazy engine's own group (`kEngineSymbols`). Used by the
// tests that check the table (test/codegen/RuntimeSymbolMapTest.cpp).
std::vector<std::string> runtimeSymbolNames();

} // namespace eco

#endif // ECO_RUNTIME_SYMBOLS_H
