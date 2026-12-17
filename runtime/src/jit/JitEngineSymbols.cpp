// The third group of the JIT symbol table: names the lazy engine itself defines and JIT code
// may reach (plans/eco-run-jit-03-symbol-table.md, "Under the lazy engine (05)"; M35e). No
// object references them by name today: lazy entries reach the resolver through the stub
// block's resolver cell. They are listed so that they resolve like any table symbol, and so
// that tooling sees the resolver (plans/eco-run-jit-05-lazy-engine.md, Design 8).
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
