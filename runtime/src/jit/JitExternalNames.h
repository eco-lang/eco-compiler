// Code compiled by a JIT refers to functions and variables outside itself by name. To report, before the code is
// linked, the names that the JIT cannot resolve, a caller needs a list of the names the code uses. This header makes
// the list from the LLVM module that the code is generated from.
//
// The list describes the module as it is at the time of the call. Any later change to the module can add or remove
// names. Code generation can also add calls to library functions that the module does not mention, such as `memcpy`.
// `codegen/JitSymbolTable.h` describes those.
//
// The function is defined in this header, so code that generates objects can use it without linking the JIT.
#pragma once

#include "llvm/IR/Module.h"

#include <string>
#include <vector>

namespace eco {

/// Returns the names of the functions and global variables that `module` declares and uses but does not define.
///
/// Four kinds of declaration are left out:
/// - one whose LLVM use list is empty, and a reference from metadata does not add to that list;
/// - an LLVM intrinsic, which is any function whose name starts with `llvm.`;
/// - an `extern_weak` one, because it is allowed to have no definition, and its address is then null;
/// - a thread-local variable, because each thread has its own copy and one address cannot stand for them all.
///
/// An `available_externally` definition counts as a definition, so its name is not in the list either. Nothing is
/// emitted for it, so the compiled code can still need that name from outside. Aliases and ifuncs are not examined.
///
/// Functions come first, then variables, each in module order. The names are spelled as in the LLVM module, without
/// any prefix that the object format adds. A module keeps its symbol names unique, so no name appears twice, except
/// the empty string, which stands for a declaration without a name.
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
