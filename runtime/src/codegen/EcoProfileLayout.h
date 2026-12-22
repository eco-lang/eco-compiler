//===- EcoProfileLayout.h - The data of the tier-0 profile (CGEN_112) -----===//
//
// What a profiled tier-0 object records and what its tier-1 lowering is told
// (plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md, Design 2
// and 5, P4: the call-site target profile; the branch profile of P3 was
// removed by user ruling U20). Plain data, no LLVM or MLIR: the engine's reader
// (runtime/src/jit/EcoUnitProfile.h) and the ThreadSanitizer project use it.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROFILE_LAYOUT_H
#define ECO_PROFILE_LAYOUT_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace eco {

// The most words one unit's block may have (CGEN_112). Numbering stops
// before the function that would pass it.
inline constexpr uint32_t kTierProfileUnitWordsMax = 8192;

/**
 * One generic call site of a profiled function (P4, Design 2): the
 * `ordinal`-th `__eco_sat_begin` call of the translated function (block and
 * instruction order), its new-argument count `n`, and the first of its
 * kProfileSiteWords words: `reached` (closures that passed the fast edge's
 * checks), `generic` (executions of the generic sequence), four pairs
 * (descriptor address, count) claimed in order of first appearance, and
 * `other` (reached closures that found the four pairs taken by other
 * descriptors). A value profile, not a flow: the words are direct counts.
 * `lost`: the probes could not be placed (the bracket was dropped).
 */
inline constexpr uint32_t kProfileSiteWords = 11;
inline constexpr uint32_t kProfileSiteEntries = 4;

struct ProfileSite {
    uint32_t ordinal = 0;
    uint32_t n = 0;
    int32_t word = -1;
    bool lost = false;
    bool operator==(const ProfileSite &o) const {
        return ordinal == o.ordinal && n == o.n && word == o.word && lost == o.lost;
    }
};

/**
 * The tier-0 profile layout of one owned function with a generic call site
 * (CGEN_112, Design 1): its member index, the shape hash of its translated
 * CFG (which the tier-1 lowering recomputes and compares before it uses the
 * feedback), its block count, and its sites in ordinal order.
 */
struct ProfileFunction {
    uint32_t member = 0;      // index into the unit's owned functions
    std::string hash;         // xxh3_64 of the shape text, 16 hex digits
    uint32_t blocks = 0;
    std::vector<ProfileSite> sites;
    // The object names no profile block (every site's probes were lost), so
    // nothing of the function is read.
    bool lost = false;
    bool operator==(const ProfileFunction &o) const {
        return member == o.member && hash == o.hash && blocks == o.blocks && sites == o.sites &&
               lost == o.lost;
    }
};

/**
 * What a tier-0 object with a profiling form records (an output, in the unit
 * facts section `profile`): the words of its block and each profiled
 * function's layout, in member order. `skipped` counts the owned functions
 * with a generic call site that got no layout (past the cap).
 */
struct ProfileLayout {
    uint32_t words = 0;
    uint32_t skipped = 0;
    std::vector<ProfileFunction> functions;
    bool empty() const { return words == 0 && skipped == 0 && functions.empty(); }
    bool operator==(const ProfileLayout &o) const {
        return words == o.words && skipped == o.skipped && functions == o.functions;
    }
};

/**
 * What a tier-1 lowering is told about its unit's behaviour (CGEN_112,
 * CGEN_113): per profiled function with a site that got arms (Design 5), the
 * arms, the canonical text of all of it and that text's BLAKE3 digest (the
 * `feedback=` key line). Immutable once made. The tier-1 lowering applies it
 * as call-site attributes (`applyUnitFeedback`, EcoProfile.h).
 */
// A site's arms (P4, Design 5 and 8): the descriptors to test, in order
// (`descs`, symbol names, from the tier-0 snapshot), the site's new-argument
// count `n` (covered by the hash, not part of the text) and, once resolved
// against the program's descriptor initializers (`resolveFeedbackArms`,
// EcoUnitLowering.h), each descriptor's `sat[n]` entry (`entries`, same
// order; empty before resolution, and "" for a descriptor without one).
struct FeedbackSite {
    uint32_t ordinal = 0;
    uint32_t n = 0;
    std::vector<std::string> descs;
    std::vector<std::string> entries;
};

struct FeedbackFunction {
    uint32_t member = 0;
    std::string hash;
    std::vector<FeedbackSite> sites;
};

struct UnitFeedback {
    std::vector<FeedbackFunction> functions;
    std::string text;     // canonical text (Design 5)
    std::string digest;   // 64 hex digits of BLAKE3(text)
};

/**
 * What a tier-1 lowering did with its request's feedback (CGEN_112,
 * `applyUnitFeedback`): the feedback's functions whose hash equalled the
 * tier-1 numbering's (`matched`) or did not, or whose member the tier-1
 * module does not define (`mismatch`). Not part of the facts: a cache hit
 * reports nothing.
 */
struct ProfileApplied {
    uint32_t matched = 0;
    uint32_t mismatch = 0;
    // P4: sites given an `eco-sat-arms` list, the arms on them (from the
    // feedback), the arms `expandSatMarkers` emitted (a name that did not
    // resolve, or a signature that differs, drops one) and those
    // `inlineArmCalls` inlined.
    uint32_t sites = 0;
    uint32_t arms = 0;
    uint32_t armsEmitted = 0;
    uint32_t armsInlined = 0;
};

} // namespace eco

#endif // ECO_PROFILE_LAYOUT_H
