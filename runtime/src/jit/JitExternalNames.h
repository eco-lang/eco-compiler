// The names a final LLVM module calls or reads from outside, for the JIT symbol table's checks
// (plans/eco-run-jit-03-symbol-table.md, "The pre-check"). Header-only, so that a library that
// does not link EcoJIT.cpp (sub-plan 05's unit lowering) can use it.
#pragma once

#include "llvm/IR/Module.h"

#include <string>
#include <vector>

namespace eco {

// The names `module` uses but does not define, other than LLVM intrinsics, extern_weak
// declarations (which may stay null) and thread-locals (sub-plan 12): what the JIT must
// resolve from outside the module. In module order; a name may repeat only if the module
// declares it twice, which LLVM does not allow.
inline std::vector<std::string> collectExternalNames(const llvm::Module &module) {
    std::vector<std::string> names;
    for (const llvm::Function &f : module.functions())
        if (f.isDeclaration() && !f.isIntrinsic() && !f.hasExternalWeakLinkage() &&
            !f.use_empty())
            names.push_back(f.getName().str());
    for (const llvm::GlobalVariable &g : module.globals())
        if (g.isDeclaration() && !g.hasExternalWeakLinkage() && !g.isThreadLocal() &&
            !g.use_empty())
            names.push_back(g.getName().str());
    return names;
}

} // namespace eco
