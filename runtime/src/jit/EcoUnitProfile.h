//===- EcoUnitProfile.h - Call-target counts and the feedback from them ---===//
//
// The JIT compiles a program in pieces called units. A unit that turns out to be
// hot may be compiled a second time, and that compile can call the likely targets
// of the unit's closure calls directly if it knows them. This component stores what
// the first compile's code counted about those targets and reduces the counts to
// the few targets worth a direct call.
//
// `EcoProfileLayout.h` defines the data at both ends. Tier-0 code, the first
// compile, counts in its unit's profile block, an array of 64-bit words, and a
// `ProfileLayout` says which words belong to which call site. The second compile,
// tier 1, is given a `UnitFeedback`: for some of the sites, a list of arms, each a
// target to test for and call directly. Both name a target by its evaluator
// descriptor, the record that describes a closure's function.
//
// The way from one to the other has three steps:
//
// - `ProfileArena` supplies the blocks. The code of a profiled unit writes to a
//   fixed address, so a unit that finds the arena full still needs memory to
//   write to. It is given the sink, a block that all such units share. Counts
//   in the sink are mixed, so they must not be read as a unit's profile. A unit
//   that uses the sink is a void unit.
// - `snapshotProfile` copies the words of a block, which the program may be
//   changing at that moment.
// - `quantiseProfile` chooses the arms. A block holds the addresses of
//   descriptors, and `DescriptorNames` turns them into symbols, which unlike the
//   addresses do not depend on where the program's data was placed.
//
// The digest of the feedback is part of the key under which a tier-1 object is
// cached, so a run that looks for an object under its own feedback finds one only
// if the same arms were chosen, in the same order, when it was made. The
// counts can differ from run to run, because the program may still be counting when
// they are copied. The choice therefore compares them only with a few thresholds. Of
// the targets that pass, one with more than half of the site's counted calls comes
// first, and the others follow by name, not by count.
//
// This profile is about the calls of one run. The run profile of
// `EcoRunProfile.h`, which lists the hot units of earlier runs, is separate.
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

/// The largest size of a `ProfileArena`, in bytes, that `profileArenaBytes` gives.
inline constexpr uint64_t kTierProfileArenaBytes = 64ull << 20;
/// The `minSamples` for `quantiseProfile` when the options of `LazyEngine` do not set
/// one: the fewest calls a site must have counted, over all its targets, to be given
/// arms.
inline constexpr uint64_t kTierSiteSamplesMin = 64;
/// The share of a site's counted calls, in percent, that a target must exceed to
/// become an arm. It is not applied when `minSamples` is 0.
inline constexpr uint64_t kTierArmShareMin = 5;
/// The most arms that `quantiseProfile` gives one site.
inline constexpr uint32_t kTierArmsMax = 2;

/// The symbols of evaluator descriptors, found by address.
///
/// It is filled with `add`, then sorted once with `seal`, and only then may `find`
/// be called. Nothing enforces that order. There is no lock either: `add` and
/// `seal` must be finished, and the table handed over with proper synchronization,
/// before another thread calls `find`. From then on any number of threads may.
///
/// `LazyEngine` fills its table from the symbols of the program's data unit, so
/// a descriptor made at run time is not in it.
struct DescriptorNames {
    std::vector<std::pair<uint64_t, std::string>> byAddress;   ///< Sorted by address once sealed.
    /// Adds the descriptor at `address`, whose symbol is `name`. Must not be called after
    /// `seal`.
    void add(uint64_t address, std::string name) { byAddress.push_back({address, std::move(name)}); }
    /// Sorts the table by address, so that `find` can search it. Call it once, after the
    /// last `add`.
    void seal();
    /// Returns the symbol of the descriptor at `address`, or null if the table does not
    /// have it. The pointer is valid until the table is changed or destroyed.
    const std::string *find(uint64_t address) const;
};

/// Returns the size in bytes that a `ProfileArena` should have in a slab of
/// `slabBytes` bytes with pages of `page` bytes, or 0 if the slab is too small to
/// have one.
///
/// The size is a sixteenth of the slab, at most `kTierProfileArenaBytes`, rounded
/// down to whole pages. It is too small if it does not hold the sink and one page
/// more. `page` must not be 0.
uint64_t profileArenaBytes(uint64_t slabBytes, uint64_t page);

/// The memory from which profiled units get their profile blocks.
///
/// `create` takes it from a `CodeSlab` in one piece. The slab keeps owning it, so
/// the arena and its blocks may be used only while the slab exists, and destroying
/// the arena gives nothing back. A block is never taken back or moved.
///
/// The arena begins with the sink, the block shared by the units for which it had no
/// room. The words of a block hold counts and the addresses of descriptors, which are
/// not heap objects, so the garbage collector need not know of them.
///
/// There is no lock. Calls of `allocate` must come one at a time, and `used` must not
/// be called during one; `LazyEngine` allocates under its link lock. The other
/// functions read values fixed by `create`. An arena must not be copied, although the
/// compiler allows it: both copies would hand out the same memory.
class ProfileArena {
public:
    /// Creates an arena of `bytes` bytes, the sink included, in `slab`. Returns null,
    /// with the slab's message in `error`, if the slab does not supply the memory.
    /// `error` is not changed otherwise.
    ///
    /// `bytes` must be at least the size of the sink, as every result of
    /// `profileArenaBytes` other than 0 is. The memory comes from
    /// `CodeSlab::allocate`, so no link window may be open.
    static std::unique_ptr<ProfileArena> create(CodeSlab &slab, uint64_t bytes, std::string &error);
    /// Hands out a block of `words` 64-bit words, all 0, and returns its address, which
    /// is a multiple of 8. Returns 0 if the arena has too little room left or if `words`
    /// is 0. It does not fall back to the sink: that is up to the caller.
    uint64_t allocate(uint32_t words);
    /// Returns the address of the sink, which has `kTierProfileUnitWordsMax` words, the
    /// most that one unit's block may have.
    uint64_t sink() const { return base_; }
    /// Returns the address of the arena's first byte. The sink is there.
    uint64_t start() const { return base_; }
    /// Returns the size of the arena in bytes, the sink included.
    uint64_t bytes() const { return bytes_; }
    /// Returns how many bytes have been handed out, the sink included.
    uint64_t used() const { return next_ - base_; }

private:
    /// Creates an arena without memory, for `create` to fill in.
    ProfileArena() = default;
    // `base_` and `next_` are addresses: the start of the arena and of its unused part.
    uint64_t base_ = 0, bytes_ = 0, next_ = 0;
};

/// Returns a copy of the `words` 64-bit words at the address `block`, which must be
/// a multiple of 8.
///
/// Any thread may call it while the program is counting in the block. Each word is
/// read whole, with a relaxed atomic load, but different words may be read at
/// different moments, so the counts of a site need not agree with each other.
std::vector<uint64_t> snapshotProfile(uint64_t block, uint32_t words);

/// Counts of what `quantiseProfile` found in one unit's profile.
struct ProfileStats {
    uint32_t functions = 0;      ///< Functions in the layout.
    uint32_t sites = 0;          ///< Call sites that have words and are not lost.
    uint32_t sitesFed = 0;       ///< Those of `sites` with enough counted calls to be given arms.
    uint32_t sitesArmed = 0;     ///< Those of `sitesFed` that got at least one arm.
    uint32_t arms = 0;           ///< Arms of all sites together.
};

/// The totals of one run's call-target profile, over all units.
///
/// The first tier-0 object of a profiled unit fixes its layout, and a unit is
/// counted here once it has one. Its profile is read at most once. Every member
/// except `units` and `voidUnits` covers only units whose profile was read for a
/// possible compile at tier 1, which need not have followed. One read only for the
/// log at exit does not count.
struct ProfileSummary {
    /// Units with a layout, those of them that use the sink, and those whose profile
    /// was read. A void unit counts as read too, although its words are not looked at.
    uint64_t units = 0, voidUnits = 0, read = 0;
    uint64_t functions = 0;     ///< The sum of `ProfileStats::functions`.
    /// Units with feedback, and those of them whose tier-1 object was found in the cache
    /// under that feedback. A hit counted in `fallbackHits` is not in `tierHits`.
    uint64_t withFeedback = 0, tierHits = 0;
    /// The sums of the members of `ProfileApplied` with these names. A unit whose tier-1
    /// object came from the cache adds nothing, and neither does a loop entry that was
    /// compiled as an object of its own.
    uint64_t matched = 0, mismatch = 0;
    /// The first four are the sums of the members of `ProfileStats` with these names. The
    /// last two are sums over `ProfileApplied`, with the exceptions given for `matched`.
    uint64_t sites = 0, sitesFed = 0, sitesArmed = 0, arms = 0, armsEmitted = 0, armsInlined = 0;
    /// Units whose tier-1 object was not found through the program manifest under this
    /// run's feedback and was then looked up under the feedback that the manifest had
    /// recorded for the unit, which may be none, and those of them whose object was
    /// found that way.
    uint64_t fallbackLookups = 0, fallbackHits = 0;
};

/// Chooses the arms of a unit's call sites from a snapshot of its profile block, and
/// returns them as feedback, or null if no site got an arm.
///
/// `words` is the snapshot, and `layout` says what its words mean. A site's total is
/// the sum of its counts: those of the targets it counted separately and the one for
/// all others. A site gets no arms if it is lost, has no words or has words beyond
/// the end of `words`, or if its total is 0 or below `minSamples`. Otherwise:
///
/// - A target becomes a candidate if `names` has its descriptor and its count is more
///   than `kTierArmShareMin` percent of the total. If `minSamples` is 0, any count
///   above 0 will do.
/// - A candidate with more than half of the total comes first. The others follow in
///   the order of their names.
/// - The first `kTierArmsMax` candidates are the arms. Because of the order by name, a
///   frequent target can be left out in favour of a rarer one.
///
/// The feedback's `text` has a line `m <member> <hash>` for each function that has a
/// site with arms, followed by a line `s <ordinal> <descriptor>...` for each such
/// site. The `entries` of its sites are left empty.
///
/// `names` must be sealed. If it is null, no site gets arms. `stats` may be null;
/// otherwise it is overwritten, even if the result is null.
std::shared_ptr<const UnitFeedback> quantiseProfile(const ProfileLayout &layout,
                                                    const std::vector<uint64_t> &words,
                                                    uint64_t minSamples, ProfileStats *stats,
                                                    const DescriptorNames *names = nullptr);

} // namespace eco::jit

#endif // ECO_JIT_UNIT_PROFILE_H
