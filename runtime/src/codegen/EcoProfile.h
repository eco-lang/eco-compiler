//===- EcoProfile.h - Call-target profiles in a unit's LLVM IR -----------===//
//
// When the JIT recompiles a hot unit, it can make the unit's closure calls
// faster if it knows which functions they reached before. This component does
// the work on LLVM IR for that: it makes the first compile's code record the
// targets of its calls, and it hands what was learned to the second compile.
//
// `EcoProfileLayout.h` describes the data, and defines the terms used here: a
// unit's members, tier 0 and tier 1, generic call sites, the profile block, the
// shape hash of a function, feedback and arms.
//
// Each compile translates the unit to IR of its own, so a call site is identified
// by its position in its function, and the shape hash guards against a function
// whose IR has another shape. Both tiers must therefore look at the same stage of
// the IR: after translation to LLVM IR and `finishReachability`, and before the
// transforms of `EcoLoopSwap.h`, which change the IR so that a call can move from
// tier-0 to tier-1 code in the middle of a loop. At that stage:
//
// - at tier 0, `numberProfileSites` hashes each function that has a call site and
//   gives its sites words in the profile block, until the limit on the block's
//   size is reached;
// - at tier 1, `applyUnitFeedback` computes the hashes again and attaches the
//   arms to the call sites of the functions whose hash is equal.
//
// The code that counts, the probes, is added much later. `addProfileCounters`
// runs after the pass that inserts GC safepoints, and after the optimiser if the
// compile runs it, so the probes must not need a safepoint. They have no calls.
// By then a call site may be gone, because the backend did not expand it or a
// pass deleted it, so `ProfilePoints` tracks the sites from the numbering to the
// probes, and `settleProfileLayout` then corrects the layout for the sites that
// were lost.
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

/// What the backend must know, and reports back, about a unit's generic call
/// sites while it lowers the unit.
///
/// At tier 0 it holds the sites that `numberProfileSites` numbered. At tier 1 it
/// has no sites and receives the arms that the backend builds.
///
/// The handles refer to parts of the LLVM module and do not own them. One becomes
/// null when what it refers to is deleted, and it does not move to a
/// replacement, so test each before use.
struct ProfilePoints {
    /// One numbered call site, and where in the IR its probes go.
    struct Site {
        uint32_t function = 0;   ///< The index in `ProfileLayout::functions`.
        uint32_t site = 0;       ///< The index in that function's `sites`.
        uint32_t word = 0;       ///< The index in the profile block of the site's first word.
        /// The site's `__eco_sat_begin` call. The backend erases it when it expands
        /// the site into its checks and calls, or keeps only the slower sequence.
        llvm::WeakVH begin;
        /// The load of the closure's descriptor, made when the backend expands
        /// the site. Null before that, and for a site that the backend does not
        /// expand.
        llvm::WeakVH desc;
        /// The basic block where the site's slower sequence, the one that suits any
        /// closure, starts. Set together with `desc`.
        llvm::WeakVH slow;
    };
    std::vector<Site> sites;
    /// For each of `sites`, 1 if `addProfileCounters` could not place its probes,
    /// and otherwise 0.
    std::vector<uint8_t> siteLost;
    /// The direct call of each arm the backend built, for it to inline.
    std::vector<llvm::WeakVH> armCalls;
    uint32_t armsEmitted = 0;   ///< As in `ProfileApplied`.
    uint32_t armsInlined = 0;   ///< As in `ProfileApplied`.
};

/// Appends to `layout`, in the order of `owned`, each function there that `m`
/// defines with at least one generic call site, with its hash and its sites. Gives
/// each site the next `kProfileSiteWords` words of the block. Does not change `m`.
///
/// `owned` holds the unit's members by their LLVM names, in which the program's
/// `main` is `eco_main`. The first function whose sites would take `layout.words`
/// past `wordsMax` is only counted in `layout.skipped`, and so is every later one
/// that has a site.
///
/// If `points` is not null, the sites are also appended to `points->sites`, and
/// `points->siteLost` is reset to 0 for every site there.
void numberProfileSites(llvm::Module &m, llvm::ArrayRef<std::string> owned, uint32_t wordsMax,
                        ProfileLayout &layout, ProfilePoints *points);

/// Attaches the arms in `feedback` to the generic call sites of `m`, and returns
/// what it did. The backend's own counts in the result, `armsEmitted` and
/// `armsInlined`, are left at 0.
///
/// `owned` is as for `numberProfileSites`. A function's feedback is used only if
/// the hash of its IR in `m`, computed here without a limit on words, equals the
/// feedback's. The arms of a site become the value of the attribute `kSatArmsAttr`
/// on its `__eco_sat_begin` call. An arm with no entry is left out, so feedback
/// that `resolveFeedbackArms` has not resolved attaches nothing.
///
/// No instruction or block is added. Call it before the loop-swap transforms, so
/// that the copies they make of a function carry the attribute too.
ProfileApplied applyUnitFeedback(llvm::Module &m, llvm::ArrayRef<std::string> owned,
                                 const UnitFeedback &feedback);

/// Makes `layout` agree with the object that was compiled, once
/// `addProfileCounters` has run: marks as lost each site that
/// `points.siteLost` marks. `layout` and `points` must come from the same
/// `numberProfileSites` call.
///
/// `namesBlock` says whether the object refers to its profile block. If it does
/// not, no probe was placed. Then every function and site is marked as lost and
/// the layout has no words, although it still lists the functions. A nonzero
/// `layout.words` thus means that the object refers to its block, which the JIT
/// engine checks when it links the object.
void settleProfileLayout(ProfileLayout &layout, const ProfilePoints &points, bool namesBlock);

/// Adds the probes of the sites in `names.profilePoints` to `m`, and sets
/// `siteLost` there for each site whose probes cannot be placed. Those are the
/// sites that the backend did not expand, and those whose `desc` or `slow` has
/// been deleted since.
///
/// The probes keep the counts that `kProfileSiteWords` describes, in the block
/// named `kUnitProfilePrefix` followed by `names.owned[0]`. That symbol is only
/// declared here, so if any probe was placed, whoever links the object must define
/// it. A copy of a site that the optimiser made, by inlining for example, gets no
/// probes.
///
/// Does nothing if `names.profiling` is `None`, if `names.profilePoints` is null
/// or has no sites, or if `names.owned` is empty.
///
/// The probes are loads, compares, branches and stores, with no call, so they can
/// be added after GC safepoints have been inserted. The loads and stores are not
/// atomic: if several threads run the code at once, counts can be lost or added
/// to the wrong target.
void addProfileCounters(llvm::Module &m, const LazyUnitNames &names);

} // namespace eco

#endif // ECO_PROFILE_H
