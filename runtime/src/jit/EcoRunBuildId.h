//===- EcoRunBuildId.h - The identity of the running eco-run binary -------===//
//
// A cached object is valid only against the exact lowering, runtime, kernels
// and LLVM it was made with, all linked into eco-run. The linker's build ID of
// the running executable, computed over its final bytes, names that binary;
// the IDs of its shared libraries cover the parts a dev build loads
// dynamically (plans/eco-run-jit-13-warm-start-cache.md, Design 3). No LLVM
// types.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_RUN_BUILD_ID_H
#define ECO_RUN_BUILD_ID_H

#include <string>
#include <vector>

namespace eco::run {

// The running executable's linker build ID as lowercase hex (NT_GNU_BUILD_ID
// on ELF, LC_UUID on Mach-O), or "" (Windows, or linked without one).
// Computed once, thread-safe.
const std::string &buildId();

// One line per other loaded object except the vDSO, sorted: "<path>:<build ID
// hex>", or "<path>:none:<size>:<mtime ns>" for an object without one
// ("<path>:none" if it cannot be stat'ed). Empty for a static executable.
// Computed once, thread-safe.
const std::vector<std::string> &sharedLibraryIds();

} // namespace eco::run

#endif // ECO_RUN_BUILD_ID_H
