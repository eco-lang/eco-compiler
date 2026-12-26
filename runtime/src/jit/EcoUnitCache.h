//===- EcoUnitCache.h - The lazy engine's view of the eco-run object cache -===//
//
// The JIT engine compiles a program while it runs. An object cache keeps some of the machine code between runs, so that
// a later run can use what it finds there instead of compiling it again. This header is the interface through which the
// engine uses such a cache.
//
// The engine compiles in units. A code unit is one function or several that are compiled together, and the data unit
// holds the program's global definitions. Compiling a unit, called lowering, gives an object file, or several for the
// data unit. A code unit is first lowered at tier 0, and one that proves busy may be lowered again at tier 1, with
// more optimisation. To be used, an object must be linked into memory, which can happen some time after the lowering,
// or not at all. Its unit is then published, which for a code unit means that calls can reach it.
//
// An entry for a unit holds one object together with its facts, a text that records what else the engine needs when
// it uses the object, such as the names of the functions' bodies and the warnings that the lowering gave. It is found
// by its key, a digest of everything that decided the object's bytes. A changed unit therefore has another key, and
// its old entry is simply not found.
//
// For an object that can be cached, the engine normally obtains a key and looks it up. A hit that passes the engine's
// checks takes the place of a newly lowered object. After a miss the engine lowers the unit. Once the unit is published
// it tells the cache, and normally hands over a copy of the new object to be stored. A cache only saves work, so an
// implementation must report a problem with finding or reading an entry as a miss.
//
// The cache also carries two records from one run to the next, which help the engine choose what to compile early:
// a list of objects that an earlier run linked, and the run profile, which `EcoRunProfile.h` describes.
//
// The engine depends on this interface and not on the library that implements it. That library uses LLVM's Support
// library and neither MLIR nor the Elm runtime, so this header must not need them either.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_UNIT_CACHE_H
#define ECO_JIT_UNIT_CACHE_H

#include "EcoJITTypes.h"   // LowerReason
#include "EcoRunProfile.h" // the run profile's types

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eco::jit {

/// A BLAKE3 digest of 256 bits.
///
/// This is another name for an array of 32 bytes, so the compiler accepts any such array.
using Digest = std::array<uint8_t, 32>;

/// What an entry of the cache holds.
///
/// The numbers are written to disk, so they must not be changed or reused. The first three kinds are objects of units.
/// The kinds from `ProgramModule` on are not objects. They are the items that `EcoProgramCache.h` keeps for a whole
/// program, numbered in the order of `ProgramItem`, and those from `PartSymbols` on are results for a
/// fragment of a program. The record of the last run lists neither.
///
/// Not all of the engine's machine code has a kind: the stub block, which `EcoJITTypes.h` describes, and an object
/// that holds only the tier-1 code for entering one running loop are not cached.
enum class CachedKind : uint32_t {
    CodeUnit = 1,   ///< A code unit's tier-0 object.
    DataUnit = 2,   ///< An object of the data unit: the only one, or one of several that divide its definitions.
    HotUnit = 3,    ///< A code unit's tier-1 object.
    ProgramModule = 16,
    ProgramPlan = 17,
    ProgramFacts = 18,
    ProgramTierFacts = 19,
    ProgramExterns = 20,
    ProgramManifest = 21,
    PartSymbols = 32,   ///< What one fragment of a program defines and names. See `EcoPartCache.h` for this and the next two.
    PartFacts = 33,     ///< What is decided about one fragment before it is lowered.
    PartLowered = 34,   ///< One fragment, lowered.
};

/// The key of one entry, with a description of the request for the cache's reports and records.
///
/// `UnitObjectCache::key` makes one. The engine can also fill one in itself, around a digest that was recorded
/// earlier.
struct UnitCacheKey {
    Digest digest{};                          ///< Identifies the entry.
    CachedKind kind = CachedKind::CodeUnit;
    std::string head;                         ///< The unit's first function (public name), or a data object's name.
    LowerReason why = LowerReason::Start;     ///< Why the object was wanted when the key was made.
    /// The buffer identifier that `lookup` gives the object. `UnitObjectCache::key` may leave it empty, and the caller
    /// then sets it before a lookup.
    std::string objectName;
};

/// The content of one entry for a unit: an object file and its facts.
struct CachedUnit {
    std::unique_ptr<llvm::MemoryBuffer> object;
    std::string facts;                        ///< In the form that `encodeUnitFacts` of `EcoUnitDigest.h` writes.
};

/// A store of compiled objects that outlasts a run, as the engine uses it.
///
/// The engine calls it from its compile threads and from other threads, several at once, so an implementation must be
/// safe to call that way. It must not touch the Elm heap or reach a point where a garbage collection can happen, must
/// not wait for anything to be written to the store, and must not end the run because of a problem with the store.
///
/// The engine keeps a plain pointer to the cache and does not own it, so the cache must outlive the engine.
class UnitObjectCache {
public:
    virtual ~UnitObjectCache() = default;
    /// Returns the key for an object of kind `kind`, whose digest an implementation must compute so that two objects
    /// that can differ get different digests.
    ///
    /// `content` is the digest of the unit's code before lowering, and `requestLines` is a text that lists the
    /// settings of this one lowering. The digest must cover both, and `kind`. If entries are kept between runs, it
    /// must also cover what the arguments do not show, such as the build of the compiler, the processor and the
    /// options of the run, and it must come out the same in a later run where all of these are the same.
    ///
    /// An implementation must copy `kind`, `head` and `why` into the key. The digest must not depend on `why`, because
    /// one object can be wanted for different reasons.
    virtual UnitCacheKey key(CachedKind kind, llvm::StringRef head, LowerReason why,
                             const Digest &content, llvm::StringRef requestLines) = 0;
    /// Returns the entry whose digest is `key.digest`, or `std::nullopt` if there is none or it cannot be used.
    ///
    /// An implementation must return only what was stored under that digest, undamaged, and must give the object the
    /// buffer identifier `key.objectName`. An entry that it rejects as damaged may be deleted.
    virtual std::optional<CachedUnit> lookup(const UnitCacheKey &key) = 0;
    /// Records that the object of `key` was linked and its unit published, and stores `toStore`, if given, as the
    /// entry of `key`.
    ///
    /// `linkedBy` is the reason for the link. It can differ from `key.why`, for example when a unit was looked up
    /// ahead of its first call and linked at that call. `toStore` is empty if the object came from the cache, and also
    /// if it is new but must not be stored. The entry is not promised: an implementation may write it in the
    /// background, after this call has returned, or not at all.
    virtual void linked(const UnitCacheKey &key, LowerReason linkedBy,
                        std::optional<CachedUnit> toStore) = 0;
    /// Reports that the entry `lookup` returned for `key` failed the engine's checks, or that a link of the unit
    /// failed and the entry may be the cause. The engine does not call this when the link failed only because there
    /// was no room for the code. `reason` is a text for the cache's reports. An implementation should delete the
    /// entry, so that it is not returned again.
    virtual void loadFailed(const UnitCacheKey &key, llvm::StringRef reason) = 0;
    /// Returns the `head` of objects of kind `kind` that the program's last recorded run linked, in the order in which
    /// they were recorded.
    ///
    /// The list may be incomplete. It can also be empty, for example if there is no record, if the record was made with
    /// another build, processor or settings that affect compiled code, or if it was not read in time. Links made in
    /// this run add nothing to the list, but it can name objects that this run has linked too. The call may wait a
    /// short time for the record to be read.
    virtual std::vector<std::string> lastRunHeads(CachedKind kind) = 0;
    /// Returns the outcome of reading the program's run profile at the start of the run, or null if there is none to
    /// give.
    ///
    /// Null means that no run profile is in use, or that it has not been read. The reading may still be going on, so
    /// a caller may ask again later, but it may also never finish. A result that is not null can still hold no
    /// profile. An implementation must not wait for the reading to finish. The default is for a cache without run
    /// profiles.
    virtual std::shared_ptr<const eco::run::cache::RunProfileRead> runProfile() { return nullptr; }
    /// Hands over what this run has observed of its units so far, to be merged into the program's run profile.
    ///
    /// An implementation that keeps the snapshot must let it replace an earlier one that has not been written, must
    /// merge it with the profile, if any, as it was read at the start of the run, and must return without waiting for
    /// the writing. The snapshot may be dropped, for example when the process exits first. The default ignores it.
    virtual void noteProfile(eco::run::cache::ProfileSnapshot) {}
};

} // namespace eco::jit

#endif // ECO_JIT_UNIT_CACHE_H
