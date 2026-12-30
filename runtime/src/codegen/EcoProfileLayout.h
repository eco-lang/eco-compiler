//===- EcoProfileLayout.h - The data of the call-target profile -----------===//
//
// The JIT recompiles functions that turn out to be hot, and the second compile
// can be better if it knows which functions the first one's closure calls
// reached. This header is the data that carries that knowledge: where the
// first compile's code records its calls, what the second is told, and what the
// second did with it.
//
// The JIT compiles in units, usually of one or more functions. A unit's owned functions are its members. The first
// compile of a unit is tier 0, and tier 1 is the optimised recompile of a hot one. A closure refers to an evaluator
// descriptor (`EvaluatorDesc`), a record that describes the function it calls, so the descriptor's address identifies
// the target of the call.
//
// A generic call site is a closure call that the lowering marked with
// `__eco_sat_begin`. Its target is known only when it runs. The site checks the
// closure and, if it can, calls through a function pointer that it loads from
// the descriptor; otherwise it runs a slower sequence that suits any closure.
//
// The data has two halves:
//
// - The profile. Tier-0 code counts the targets of its generic call sites in
//   an array of 64-bit words called the unit's profile block. `ProfileLayout`
//   says which words belong to which site. It holds no counts.
// - The feedback. `UnitFeedback` names, for some of those sites, the likely
//   targets. Each is an arm: tier-1 code compares the closure's descriptor
//   with the arm's and, if they are equal, makes a direct call: one that names
//   its function, and so can be inlined, unlike a call through a loaded pointer.
//
// The two compiles are matched by a hash of each function's shape, because a
// site is known only by its position in the function.
//
// The header needs only the standard library, so that code which reads a
// profile can include it without LLVM or MLIR.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROFILE_LAYOUT_H
#define ECO_PROFILE_LAYOUT_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace eco {

/// The most 64-bit words the profile block of one unit may have.
///
/// The first function whose sites would pass it gets no words, and neither does
/// any later function of the unit.
inline constexpr uint32_t kTierProfileUnitWordsMax = 8192;

/// The number of words one call site has in its unit's profile block.
///
/// In order, they are:
///
/// - 0: how many times a closure passed the site's checks (its missing
///   arguments, their kinds and its result kind fit the site, and its function
///   takes at most `SAT_MAX_ARITY` arguments) and so had its descriptor read;
/// - 1: how many times the site ran the slower sequence. That includes
///   closures counted in word 0 whose descriptor holds no function pointer for
///   the site;
/// - 2 to 9: `kProfileSiteEntries` pairs of a descriptor's address and the
///   number of closures counted in word 0 that had it. A pair is taken by the
///   first descriptor that finds it empty, and an empty pair is all 0;
/// - 10: how many closures counted in word 0 had a descriptor that found every
///   pair taken by another.
inline constexpr uint32_t kProfileSiteWords = 11;
/// The number of different targets a call site can count separately.
inline constexpr uint32_t kProfileSiteEntries = 4;

/// Where one generic call site of a profiled function records its calls.
struct ProfileSite {
    /// The site's position among the function's `__eco_sat_begin` calls, the
    /// markers that begin a generic call, in block and instruction order.
    uint32_t ordinal = 0;
    uint32_t n = 0;        ///< The number of new arguments the call supplies.
    /// The index in the unit's block of the first of the site's
    /// `kProfileSiteWords` words, or -1 if the object has no block.
    int32_t word = -1;
    /// Whether the counting code could not be placed. The site's words, if it
    /// has any, then count nothing.
    bool lost = false;
    /// Returns whether all members are equal.
    bool operator==(const ProfileSite &o) const {
        return ordinal == o.ordinal && n == o.n && word == o.word && lost == o.lost;
    }
};

/// The profile layout of one function that has a generic call site.
struct ProfileFunction {
    uint32_t member = 0;      ///< The function's index among the unit's members.
    /// The hash of the function's translated LLVM IR, before the backend changes
    /// it, as 16 hexadecimal digits. It covers the name, the type, the instruction
    /// opcodes, the control flow and, for each generic call site, the argument
    /// count, the argument kinds and the result kind. Tier 1 computes it again and
    /// uses the function's feedback only if it is equal.
    std::string hash;
    uint32_t blocks = 0;      ///< The number of basic blocks in that IR.
    std::vector<ProfileSite> sites;   ///< In `ordinal` order.
    /// Whether the object has no profile block, because every site in the
    /// layout is lost. It is then set for every function in the layout.
    bool lost = false;
    /// Returns whether all members are equal.
    bool operator==(const ProfileFunction &o) const {
        return member == o.member && hash == o.hash && blocks == o.blocks && sites == o.sites &&
               lost == o.lost;
    }
};

/// What the words of a tier-0 object's profile block mean.
///
/// It is empty for an object that was not compiled to record a profile. A layout
/// that is not empty is stored with the object in the JIT's object cache.
struct ProfileLayout {
    /// The size of the block in 64-bit words. It is 0 when every site in the
    /// layout is lost, although `functions` still lists them.
    uint32_t words = 0;
    /// The number of functions with a generic call site that have no layout,
    /// because of `kTierProfileUnitWordsMax`.
    uint32_t skipped = 0;
    std::vector<ProfileFunction> functions;   ///< In `member` order.
    /// Returns whether there is nothing to report: no words, no function and
    /// none skipped.
    bool empty() const { return words == 0 && skipped == 0 && functions.empty(); }
    /// Returns whether all members are equal.
    bool operator==(const ProfileLayout &o) const {
        return words == o.words && skipped == o.skipped && functions == o.functions;
    }
};

/// The arms of one generic call site: the targets tier-1 code tests for, in the
/// order it tests them.
struct FeedbackSite {
    uint32_t ordinal = 0;               ///< As in `ProfileSite`.
    uint32_t n = 0;                     ///< As in `ProfileSite`.
    std::vector<std::string> descs;     ///< The symbol of each arm's evaluator descriptor.
    /// For each of `descs`, in the same order, the symbol of the function to call
    /// directly with `n` new arguments. This vector is empty in feedback whose arms
    /// `resolveFeedbackArms` has not resolved. An empty string means that no such
    /// function was found, and that arm is left out.
    std::vector<std::string> entries;
};

/// The feedback for one function of a unit.
///
/// Sites without arms are left out, and so are functions with no site left. A
/// position in `sites` or in `UnitFeedback::functions` is therefore not a position
/// in the profile's lists: `ordinal` and `member` identify the site and function.
struct FeedbackFunction {
    uint32_t member = 0;    ///< As in `ProfileFunction`.
    std::string hash;       ///< The `ProfileFunction::hash` of the profile the feedback was made from.
    std::vector<FeedbackSite> sites;
};

/// What a tier-1 compile is told about the calls its unit made at tier 0.
///
/// It is an instruction made from a profile, not the profile itself: it holds no
/// counts. It is shared as `const` once made, and `resolveFeedbackArms` does not
/// change the object it is given.
///
/// `digest` identifies the feedback in the key of a cached object. An object made
/// only to look up such a key may have a digest and nothing else.
struct UnitFeedback {
    std::vector<FeedbackFunction> functions;
    /// The members, hashes, ordinals and descriptors in `functions`, written in
    /// one fixed form. It leaves out `n` and `entries`, so resolving the arms
    /// changes neither the text nor the digest.
    std::string text;
    std::string digest;   ///< The BLAKE3 hash of `text`, as 64 hexadecimal digits.
};

/// Counts of what one tier-1 compile did with its feedback.
///
/// They are not stored with a cached object, so they are all 0 for a unit whose
/// tier-1 object came from the cache.
struct ProfileApplied {
    uint32_t matched = 0;       ///< Functions of the feedback whose hash was equal.
    /// Functions of the feedback whose hash differed, or that the tier-1 module
    /// does not define or defines without a generic call site.
    uint32_t mismatch = 0;
    uint32_t sites = 0;         ///< Call sites given at least one arm.
    uint32_t arms = 0;          ///< Arms given to those sites.
    /// Tests with a direct call that the backend made for arms. This can be below
    /// `arms`, because an arm is dropped if, for example, its symbols are not in the
    /// module or its function's type does not fit the call. It can also be above,
    /// because a copy made of a function for loop swapping has the arms too.
    uint32_t armsEmitted = 0;
    uint32_t armsInlined = 0;   ///< Direct calls counted in `armsEmitted` that were then inlined.
};

} // namespace eco

#endif // ECO_PROFILE_LAYOUT_H
