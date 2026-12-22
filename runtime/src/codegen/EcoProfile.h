//===- EcoProfile.h - Tier-0 profile numbering and probes (CGEN_112) ------===//
//
// The tier-0 target profile of plans/jit-runtime-opt-01-branch-hints-and-
// guarded-inlining.md (Design 1, 2, P4; the branch profile of P3 was removed
// by user ruling U20). On the translated LLVM IR of a unit, after
// `finishReachability` and before the loop-swap transforms (the last point
// where both tiers have the same IR), `numberProfileSites` gives each owned
// function that has a generic call site (`__eco_sat_begin`):
//
// - a shape hash (xxh3_64 over its type, block and instruction counts, every
//   opcode, every block's successors, every switch case value and each
//   site's constants), which the tier-1 lowering recomputes and compares
//   before it uses any count;
// - kProfileSiteWords words per site in the unit's block.
//
// `addProfileCounters` adds the site probes after RS4GC, beside the unit
// counters (CGEN_108): plain loads, compares and stores, no call, no
// safepoint, no data.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROFILE_H
#define ECO_PROFILE_H

#include "EcoUnitLowering.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/IR/ValueHandle.h"

#include <cstdint>
#include <string>
#include <vector>

namespace llvm {
class Module;
}

namespace eco {

struct LazyUnitNames;

/**
 * The side table from the numbering to the probes, holding the translated IR
 * it belongs to by value handles (which follow the instructions through
 * every block split and rename of the backend).
 */
struct ProfilePoints {
    // One entry per numbered generic call site (`ProfileSite`): its
    // `__eco_sat_begin` call (numbering), and the descriptor load and the
    // generic sequence's block `expandSatMarkers` made for it, where
    // `addProfileCounters` puts the site's probes. `siteLost` (output, per
    // entry): the probes could not be placed.
    struct Site {
        uint32_t function = 0;   // index into ProfileLayout::functions
        uint32_t site = 0;       // index into that function's sites
        uint32_t word = 0;
        llvm::WeakVH begin;
        llvm::WeakVH desc;
        llvm::WeakVH slow;
    };
    std::vector<Site> sites;
    std::vector<uint8_t> siteLost;
    // Tier 1: the arm calls `expandSatMarkers` emitted (for
    // `inlineArmCalls`) and what was done with them.
    std::vector<llvm::WeakVH> armCalls;
    uint32_t armsEmitted = 0;
    uint32_t armsInlined = 0;
};

// Numbers and hashes the generic call sites (`__eco_sat_begin` calls) of
// the owned functions `owned` of `m` (public names; `main` is `eco_main`) in
// member order, appending to `layout` (whose `words` grows by
// kProfileSiteWords per site) and, when `points` is not null, to the side
// table. A function whose sites would take `layout.words` past `wordsMax`,
// and every later one, gets no layout (`skipped`). Changes nothing in `m`.
void numberProfileSites(llvm::Module &m, llvm::ArrayRef<std::string> owned, uint32_t wordsMax,
                        ProfileLayout &layout, ProfilePoints *points);

// The tier-1 half (CGEN_113, Design 8): for each function of `feedback`
// whose member `owned[member]` `m` defines and whose shape hash, recomputed
// here on `m` (the numbering above, uncapped), equals the feedback's, and for
// each of its sites whose arms are resolved (`FeedbackSite::entries`), sets
// the call-site string attribute `eco-sat-arms` = "<desc> <entry> ..." on the
// `ordinal`-th `__eco_sat_begin` call (pairs with an empty entry left out),
// which `expandSatMarkers` reads. Adds no instruction and no block. Called
// on the translated tier-1 module before the loop-swap transforms, so loop
// entries clone the attribute. Returns what it did.
ProfileApplied applyUnitFeedback(llvm::Module &m, llvm::ArrayRef<std::string> owned,
                                 const UnitFeedback &feedback);

// The layout a lowering reports, after `addProfileCounters` (CGEN_112): each
// site with a flag in `points.siteLost` is marked lost; and when the object
// names no block (`namesBlock` false: no probe references it), the layout
// keeps its functions, all lost with every site lost, but has no words, so
// it says what the object does (the engine's link check: the object names
// its block exactly when the layout has words).
void settleProfileLayout(ProfileLayout &layout, const ProfilePoints &points, bool namesBlock);

// The probes of `names.profilePoints` into `__eco_prof.<names.owned[0]>`
// (nothing without a profiling form), per site a value profile with no call
// and no safepoint: in the generic sequence's block `generic += 1`; right
// after the descriptor load `reached += 1`, then the first pair's count when
// its descriptor is the closure's, else (an out-of-line chain) the first pair
// holding it or the first empty pair (claimed), else `other += 1`. Sets
// `profilePoints->siteLost` for each site whose probes could not be placed.
void addProfileCounters(llvm::Module &m, const LazyUnitNames &names);

} // namespace eco

#endif // ECO_PROFILE_H
