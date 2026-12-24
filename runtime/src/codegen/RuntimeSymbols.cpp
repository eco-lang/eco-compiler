//===- RuntimeSymbols.cpp - JIT Symbol Registration for Eco Runtime -------===//

#include "RuntimeSymbols.h"

#include "EcoJIT.h"
#include "JitSymbolTable.h"

#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/Mangling.h"

namespace eco {
namespace {

/// Calls `f` with each entry of the JIT symbol table in turn: the archive symbols, then the libcalls, then the engine
/// symbols.
template <typename F> void forEachEntry(F &&f) {
    for (std::size_t i = 0; i < jit::kArchiveSymbolCount; ++i) f(jit::kArchiveSymbols[i]);
    for (std::size_t i = 0; i < jit::kLibcSymbolCount; ++i) f(jit::kLibcSymbols[i]);
    for (std::size_t i = 0; i < jit::kEngineSymbolCount; ++i) f(jit::kEngineSymbols[i]);
}

} // namespace

llvm::Error registerRuntimeSymbols(eco::EcoJIT &engine) {
    return engine.registerSymbols([](llvm::orc::MangleAndInterner interner) {
        llvm::orc::SymbolMap map;
        forEachEntry([&](const jit::SymbolEntry &e) {
            // A name in the table twice would silently get the later address. An entry does not say whether it is a
            // function or a variable, so none is flagged as callable.
            map[interner(e.name)] = llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(e.address), llvm::JITSymbolFlags::Exported);
        });
        return map;
    });
}

std::vector<std::string> runtimeSymbolNames() {
    std::vector<std::string> names;
    forEachEntry([&](const jit::SymbolEntry &e) { names.emplace_back(e.name); });
    return names;
}

} // namespace eco
