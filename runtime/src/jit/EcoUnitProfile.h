//===- EcoUnitProfile.h - The profile arena and its reader (CGEN_112) -----===//
//
// The engine's half of the tier-0 target profile of plans/jit-runtime-opt-01-
// branch-hints-and-guarded-inlining.md (Design 3, 5, P4; the branch profile of
// P3 was removed by user ruling U20):
//
// - `ProfileArena`: whole pages taken from the code slab in `start`, before
//   any unit is linked (as the counter page), from which each profiled unit
//   gets its block when its first tier-0 object is linked; a unit that finds
//   the arena full is given the shared sink and its counts are never read.
//   Integers and descriptor addresses only, never a root, never code.
// - `quantiseProfile`: the feedback of Design 5 (each site's arms, the
//   canonical text and its digest) from one snapshot of a unit's block.
//
// The header includes neither LLVM nor MLIR.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_UNIT_PROFILE_H
#define ECO_JIT_UNIT_PROFILE_H

#include "../codegen/EcoProfileLayout.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace eco::jit {

class CodeSlab;

// The arena's size bound.
inline constexpr uint64_t kTierProfileArenaBytes = 64ull << 20;
// Target feedback (P4, Design 5 and 5a). A site whose table (its four counts
// plus `other`) holds fewer than kTierSiteSamplesMin gets no arms; a target is
// an arm when its count is above kTierArmShareMin percent of the table; at
// most kTierArmsMax
// arms, a target above half the table first, the others by descriptor name
// (so near-equal targets never swap places between runs). Provisional.
inline constexpr uint64_t kTierSiteSamplesMin = 64;
inline constexpr uint64_t kTierArmShareMin = 5;
inline constexpr uint32_t kTierArmsMax = 2;

/**
 * The run's evaluator descriptors by address (P4, Design 5): filled from the
 * data unit's linked symbols (`__eco_evaldesc_*`) on compile thread 0 before
 * main, immutable afterwards, read without a lock (the monitor thread's
 * snapshot). An address it does not hold (a kernel-built closure's
 * descriptor) has no name.
 */
struct DescriptorNames {
    std::vector<std::pair<uint64_t, std::string>> byAddress;   // sorted by address
    // Adds a descriptor (before `seal`).
    void add(uint64_t address, std::string name) { byAddress.push_back({address, std::move(name)}); }
    // Sorts the table; call once, after the last `add`.
    void seal();
    // The descriptor's name, or null.
    const std::string *find(uint64_t address) const;
};

// The arena's size for a slab of `slabBytes` with pages of `page` bytes:
// min(kTierProfileArenaBytes, slabBytes / 16) rounded down to pages; 0 when
// that is less than one page plus the sink (profiling is then off for the run).
uint64_t profileArenaBytes(uint64_t slabBytes, uint64_t page);

class ProfileArena {
public:
    // Takes `bytes` (a `profileArenaBytes` result) from `slab`. The first
    // kTierProfileUnitWordsMax words are the sink. Null with the slab's
    // message in `error` when the slab has no room.
    static std::unique_ptr<ProfileArena> create(CodeSlab &slab, uint64_t bytes, std::string &error);
    // A block of `words` words, 8-byte aligned and zero, or 0 when the arena
    // has no room left. Not thread-safe: the engine calls it under its link
    // lock.
    uint64_t allocate(uint32_t words);
    uint64_t sink() const { return base_; }
    uint64_t start() const { return base_; }
    uint64_t bytes() const { return bytes_; }
    // Bytes handed out, the sink included.
    uint64_t used() const { return next_ - base_; }

private:
    ProfileArena() = default;
    uint64_t base_ = 0, bytes_ = 0, next_ = 0;
};

// Relaxed 8-byte loads of `words` words at `block` (any thread; the mutator
// may be writing them).
std::vector<uint64_t> snapshotProfile(uint64_t block, uint32_t words);

struct ProfileStats {
    uint32_t functions = 0;      // with a layout
    uint32_t sites = 0;          // generic call sites with words (not lost)
    uint32_t sitesFed = 0;       // sites with at least the minimum `reached`
    uint32_t sitesArmed = 0;     // sites that got arms
    uint32_t arms = 0;           // arms over those
};

// A run's totals (CGEN_112; `LazyEngine::profileSummary`, the `--verbose`
// line): profiled units linked, those whose block was read for tier-up and,
// over those, the snapshot's `ProfileStats`, the units with feedback, those
// whose tier-1 object came from the cache, and what `applyUnitFeedback` did
// in the fresh tier-1 lowerings (functions matched and mismatched).
struct ProfileSummary {
    uint64_t units = 0, voidUnits = 0, read = 0;
    uint64_t functions = 0;
    uint64_t withFeedback = 0, tierHits = 0;
    uint64_t matched = 0, mismatch = 0;
    // Over the snapshots, sites with words, with enough samples, with arms,
    // and the arms; over the fresh tier-1 lowerings, the arms emitted and
    // inlined.
    uint64_t sites = 0, sitesFed = 0, sitesArmed = 0, arms = 0, armsEmitted = 0, armsInlined = 0;
    // U21 (JITC_001): tier jobs whose lookup with this run's feedback missed and that looked up
    // the manifest's recorded feedback instead, and those that found their object that way.
    uint64_t fallbackLookups = 0, fallbackHits = 0;
};

// The feedback of `layout` from `words` (Design 5, P4): each site that is
// not lost, with at least `minSamples` in its table (kTierSiteSamplesMin is
// the engine's default), gets arms by the rule above from the descriptors
// `names` knows (none without `names`); with `minSamples` 0 every named
// target with a count is an arm. The canonical text has per function with a
// site with arms `m <member> <hash>`, then `s <ordinal> <descriptor>...` per
// such site. Null when no site got arms. `stats` (when not null) is filled
// either way.
std::shared_ptr<const UnitFeedback> quantiseProfile(const ProfileLayout &layout,
                                                    const std::vector<uint64_t> &words,
                                                    uint64_t minSamples, ProfileStats *stats,
                                                    const DescriptorNames *names = nullptr);

} // namespace eco::jit

#endif // ECO_JIT_UNIT_PROFILE_H
