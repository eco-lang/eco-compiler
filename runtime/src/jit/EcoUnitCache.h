//===- EcoUnitCache.h - The lazy engine's view of the eco-run object cache -===//
//
// eco-run keeps the object of every unit it linked in a cache directory, so a
// later run of the same program lowers only the units whose content changed
// (plans/eco-run-jit-13-warm-start-cache.md, JITC_001..003). The engine sees
// the cache through `UnitObjectCache`: between building a unit's module and
// lowering it, the engine computes the unit's key and looks it up; a hit is
// handed to the same link and publication as a freshly lowered object; after
// a unit linked, the engine tells the cache, which stores a missed object in
// the background.
//
// Every call may come from any compile thread at once. None touches the Elm
// heap, reaches a GC safepoint (HEAP_102) or waits for the cache's writer, and
// none fails the run: any problem of the cache is a miss.
//
// This header has only LLVM Support types: the cache library (EcoRunCache)
// links no MLIR and no runtime.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_UNIT_CACHE_H
#define ECO_JIT_UNIT_CACHE_H

#include "EcoJITTypes.h"   // LowerReason
#include "EcoRunProfile.h" // the run profile's types (JITC_007)

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eco::jit {

// A BLAKE3-256 digest.
using Digest = std::array<uint8_t, 32>;

/**
 * What an entry holds: the object of one code unit, of the tier-1 re-lowering
 * of one code unit (`HotUnit`, plans/eco-run-tiering-07-cache.md, CGEN_107),
 * or of the data unit (or one of its slices under JITLink). The stub block is
 * never cached.
 *
 * Kinds 16 to 21 are the items of a program set (EcoProgramCache.h, plans/eco-run-tiering-12-lazy-
 * cached-startup.md A3), in `ProgramItem` order; the last-run record never holds them.
 */
enum class CachedKind : uint32_t {
    CodeUnit = 1,
    DataUnit = 2,
    HotUnit = 3,
    ProgramModule = 16,
    ProgramPlan = 17,
    ProgramFacts = 18,
    ProgramTierFacts = 19,
    ProgramExterns = 20,
    ProgramManifest = 21,
};

/**
 * The key of one entry, as `UnitObjectCache::key` computed it, with what the
 * report file and the last-run record say about it.
 */
struct UnitCacheKey {
    Digest digest{};                          // the entry key (Design 4.1); names the file
    CachedKind kind = CachedKind::CodeUnit;
    std::string head;                         // the head's public name; the object name for data
    LowerReason why = LowerReason::Start;     // the reason of the job that looked it up
    std::string objectName;                   // the buffer identifier a hit's object gets
};

/**
 * A verified entry: its object and its facts, owned by the caller.
 */
struct CachedUnit {
    std::unique_ptr<llvm::MemoryBuffer> object;
    std::string facts;                        // encodeUnitFacts's bytes (EcoUnitDigest.h)
};

/**
 * The engine's interface to the cache (implemented by eco::run::cache::Cache).
 */
class UnitObjectCache {
public:
    virtual ~UnitObjectCache() = default;
    // The entry key of an object of `kind` whose unit module has digest
    // `content` and whose lowering request has the key lines `requestLines`.
    virtual UnitCacheKey key(CachedKind kind, llvm::StringRef head, LowerReason why,
                             const Digest &content, llvm::StringRef requestLines) = 0;
    // A verified entry, or std::nullopt on a miss (absent, rejected, an I/O
    // error). A rejected entry is deleted.
    virtual std::optional<CachedUnit> lookup(const UnitCacheKey &key) = 0;
    // `key`'s object linked and its unit was published (HEAP_102). After a
    // miss `toStore` holds a copy of the object and its facts, queued for the
    // writer; after a hit it is std::nullopt.
    virtual void linked(const UnitCacheKey &key, LowerReason linkedBy,
                        std::optional<CachedUnit> toStore) = 0;
    // The entry `lookup` returned for `key` failed the engine's pre-link check
    // or its link: delete it.
    virtual void loadFailed(const UnitCacheKey &key, llvm::StringRef reason) = 0;
    // The heads of the last-run record's entries of `kind`, in first-link
    // order, if the record's engine key equals this run's; else empty.
    virtual std::vector<std::string> lastRunHeads(CachedKind kind) = 0;
    // The run profile (JITC_007, plans/jit-runtime-opt-02-cached-profiles.md): the profile as
    // read at the cache's opening, or null (none, refused, the switch `off`, or the reader not
    // done yet: a caller asks again later). Never blocks.
    virtual std::shared_ptr<const eco::run::cache::RunProfileRead> runProfile() { return nullptr; }
    // A snapshot of this run's observations, merged with the profile read at opening and written
    // by the cache's writer; replaces a snapshot not yet written. Returns at once.
    virtual void noteProfile(eco::run::cache::ProfileSnapshot) {}
};

} // namespace eco::jit

#endif // ECO_JIT_UNIT_CACHE_H
