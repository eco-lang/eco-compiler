//===- EcoPartCache.h - The loader's view of eco-run's cache of fragments --===//
//
// When a program is lowered fragment by fragment, the result for each fragment can be kept and used again for a program
// that has the same fragment in it, such as the next version of an edited program. This is the interface through which the
// loader keeps them. `Cache`, in EcoRunCache.h, implements it. What the entries hold is known only to
// `lowerProgramInParts`, in EcoProgramParts.h.
//
// Like the other interfaces to the cache, this needs neither MLIR nor the Elm runtime.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PART_CACHE_H
#define ECO_PART_CACHE_H

#include "EcoUnitCache.h"

#include "llvm/Support/MemoryBuffer.h"

#include <memory>
#include <string>

namespace eco::jit {

/// A store of the results for single fragments that outlasts a run.
///
/// Both functions are called from several threads at once. A problem with the store must not end the run.
class PartCache {
public:
    virtual ~PartCache() = default;
    /// Returns the bytes stored as `kind` under `content`, or null if there are none or they cannot be used.
    ///
    /// `kind` is one of the kinds of fragments, and `content` a digest of all that the result depends on, except the
    /// build of eco-run and its settings, which an implementation must add. It must return only bytes that were stored
    /// under all of these, undamaged.
    virtual std::unique_ptr<llvm::MemoryBuffer> loadPart(CachedKind kind, const Digest &content) = 0;
    /// Hands over `bytes`, which must not be empty, to be stored as `kind` under `content`, in place of what is there.
    /// They may be written in the background, or not at all. An implementation must decline them if an environment
    /// variable that its keys cover has changed since the keys were made.
    virtual void storePart(CachedKind kind, const Digest &content, std::string bytes) = 0;
};

} // namespace eco::jit

#endif // ECO_PART_CACHE_H
