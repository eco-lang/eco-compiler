//===- EcoProgramManifest.h - The unit manifest of a program set -----------===//
//
// The manifest item of eco-run's program cache (plans/eco-run-tiering-12-lazy-cached-startup.md,
// A4; JITC_006). Per program key and set id: for each code unit, data slice and tier-1 unit whose
// entry key a run computed, the digest of its lowering request and that entry key. A later run of
// the same set looks a unit up with the entry key directly, without building its unit module or
// digesting it, when its request digest is the one recorded; otherwise (another request, a missing
// or rejected entry, a failed check) it takes the usual path and records the key it computed.
//
// Used only by the lookup the engine makes anyway, at the same moment and for the same reason
// (JITC_001's rules unchanged): nothing is prefetched or preloaded from it. Thread-safe.
//
// Version 2 (U21, the tier-1 lookup's fallback): a tier-1 entry also records the feedback of the
// request it keyed (none, or the 32 bytes of its digest: the request's `feedback=` line names the
// digest only, so the request's key lines can be rebuilt from it). A tier job whose lookup with
// this run's feedback misses may look up the recorded request instead: the same request with the
// recorded feedback, whose digest must equal the recorded request digest.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_MANIFEST_H
#define ECO_PROGRAM_MANIFEST_H

#include "EcoUnitCache.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace eco::jit {

// The feedback a tier-1 entry's request carried (U21): none, or its digest.
struct ManifestHotFeedback {
    bool present = false;
    Digest digest{};
    bool operator==(const ManifestHotFeedback &o) const {
        return present == o.present && (!present || digest == o.digest);
    }
};

class ProgramManifest {
public:
    // The entry kinds a manifest holds: code units, data slices (by slice index; the unsliced
    // data unit is slice 0) and tier-1 units.
    static bool holds(CachedKind kind) {
        return kind == CachedKind::CodeUnit || kind == CachedKind::DataUnit ||
               kind == CachedKind::HotUnit;
    }

    using HotFeedback = ManifestHotFeedback;

    // The entry key recorded for (`kind`, `id`) when its request digest is `request`.
    std::optional<Digest> find(CachedKind kind, uint32_t id, const Digest &request) const;
    // Records (or replaces) the entry key of (`kind`, `id`) for request digest `request`, and for
    // a tier-1 entry the feedback of that request (required for kind `HotUnit`, ignored otherwise).
    void record(CachedKind kind, uint32_t id, const Digest &request, const Digest &entry,
                std::optional<HotFeedback> feedback = std::nullopt);
    // U21: the feedback recorded with tier-1 unit `id`'s entry, or nothing when no tier-1 entry
    // is recorded for it.
    std::optional<HotFeedback> hotFeedback(uint32_t id) const;

    // A counter that grows with every change (the serialiser stores when it moved).
    uint64_t generation() const;
    size_t size() const;

    // The item's bytes (deterministic: entries in (kind, id) order), and their decoder, which
    // replaces the content only when every field is well formed.
    std::string encode() const;
    llvm::Error decode(llvm::StringRef bytes);

    // Hits through the manifest and its misses (no entry, another request), for the report.
    void noteHit() const;
    void noteMiss() const;
    uint64_t hits() const;
    uint64_t misses() const;

    // R-B37: misses whose entry key was reused for the store (no digest), and, on test hosts
    // with the check on, how many such keys were recomputed and how many differed.
    std::atomic<uint64_t> reused{0}, keysChecked{0}, keysDiffer{0};

private:
    struct Entry {
        Digest request{}, entry{};
        HotFeedback feedback;   // kind HotUnit only
    };
    static uint64_t slot(CachedKind kind, uint32_t id) { return ((uint64_t)kind << 32) | id; }

    mutable std::mutex mu_;
    std::unordered_map<uint64_t, Entry> map_;
    uint64_t generation_ = 0;
    mutable uint64_t hits_ = 0, misses_ = 0;
};

// The request digest of a unit's lowering request key lines (`appendUnitRequestKey`).
Digest manifestRequestDigest(llvm::StringRef requestLines);

} // namespace eco::jit

#endif // ECO_PROGRAM_MANIFEST_H
