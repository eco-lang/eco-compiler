//===- EcoLoopSwapPage.h - The swap page of hot loop swapping -------------===//
//
// Loop swapping lets a call that is running a loop in tier-0 code, the form a
// unit (what the JIT compiles together) first runs in, go on in tier-1 code, a
// more optimized form, without returning first. The two sides are compiled
// separately, and the engine decides while the program runs when the jump may be
// made. The swap page is the memory through which the three communicate.
//
// The jump starts at a swap site, the test that tier-0 code makes on each back
// edge of the loop, and lands in a loop entry, a tier-1 copy of the function that
// starts at the loop's header. The back edges of one loop share one site number.
// The page holds:
//
// - the transfer area, through which a site hands the loop's values to the
//   entry, except parameters, which the jump passes as arguments. All units share
//   it;
// - words that a site tests to learn whether it may jump, and where to;
// - a transfers word for each unit, or in the lazy layout below for each unit with
//   loop words, which counts the jumps its sites made;
// - in the lazy layout, the requests word and the wait word, described below.
//
// There are two layouts, one for each scheme that `LoopSwap` in
// `EcoObjectLowering.h` describes. In the eager layout (`SwapPage::create`) each
// unit has a swap word, followed by its transfers word. The swap word is 0 until
// the unit is armed, and then holds the address of its swap table, the addresses
// of its loop entries by site number.
//
// In the lazy layout (`SwapPage::createLazy`) an entry is made only when a
// running loop asks for it, so each loop has a loop word of its own. A unit's
// region is its transfers word followed by its loop words. `kLoopWordNever` in
// `EcoObjectLowering.h` lists the values of a loop word. The engine wants a
// site by storing a countdown in its loop word. The site counts it down to 0
// and then makes its request: it adds 1 to the requests word, which all units
// share. If an entry can be made, the engine arms the loop word with its
// address. Normally the loop goes on in tier-0 code meanwhile, but if the wait
// word is not 0 when the site has made its request, the site waits for the
// answer. `LoopRequestScanner` finds the requests.
//
// The transfer area can hold references to heap objects, but the garbage collector
// neither reads nor updates it. That is sound because no collection can happen
// between a site's first store into the area and the entry's last load from it.
// The area needs no lock, because only one thread runs program code. That code uses
// non-atomic loads and stores on the page, and the functions here use atomic ones.
//
// The page is made of whole pages of the code slab that no link shares, so it stays
// readable and writable. This header includes no LLVM header.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_LOOP_SWAP_PAGE_H
#define ECO_JIT_LOOP_SWAP_PAGE_H

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace eco::jit {

class CodeSlab;

/// The memory that swap sites, loop entries and the engine share in one run, in
/// either the eager or the lazy layout.
///
/// `create` and `createLazy` take the memory from a code slab, which keeps it until
/// the slab is destroyed. A `SwapPage` only refers to it: destroying one frees
/// nothing in the slab, a copy refers to the same words, and none may be used after
/// the slab is gone. A moved-from `SwapPage` may only be assigned to or destroyed.
///
/// Any thread may call the functions declared here: they access the shared words
/// atomically, and do not change the object itself. What must have happened before a
/// store is said at each function.
///
/// Units are numbered from 0. The functions that return an address check neither the
/// layout nor their arguments.
class SwapPage {
public:
    /// Creates a page with the eager layout for `units` units and a transfer area of
    /// `areaWords` 8-byte words, all zero. Returns null, with the slab's
    /// `exhaustedMessage` in `error`, if `slab` cannot supply the memory. Otherwise
    /// `error` is left alone.
    ///
    /// It must be called while no link window of `slab` is open, and before any code
    /// that uses the page is linked. `areaWords` must be at least `kSwapAreaWords`, which
    /// is not checked: sites store up to that many words, whatever the size given here.
    static std::unique_ptr<SwapPage> create(CodeSlab &slab, uint32_t units, uint32_t areaWords,
                                            std::string &error);
    /// Creates a page with the lazy layout for `wordsPerUnit.size()` units and a
    /// transfer area of `areaWords` 8-byte words, all zero. Unit `u` gets a region with
    /// `wordsPerUnit[u]` loop words, or no region if that is 0. Failure, the time of the
    /// call and the least `areaWords` are as for `create`.
    ///
    /// `wordsPerUnit[u]` must be at least the number of loops that have sites in the
    /// unit's tier-0 code. It may be larger. This is not checked, and code with more
    /// loops would use words beyond its region, which may belong to another unit.
    static std::unique_ptr<SwapPage> createLazy(CodeSlab &slab, uint32_t areaWords,
                                                const std::vector<uint32_t> &wordsPerUnit,
                                                std::string &error);
    /// Returns whether the page has the lazy layout.
    bool lazy() const { return lazy_; }

    /// Returns the address of the transfer area, the value of the symbol `kSwapAreaName`.
    uint64_t areaAddress() const { return base_; }
    /// Returns the address of the swap word of unit `u`, the value of the unit's
    /// `kSwapWordPrefix` symbol in the eager layout. The transfers word follows it. The
    /// result means nothing in the lazy layout.
    uint64_t wordAddress(uint32_t u) const { return base_ + 8ull * areaWords_ + 16ull * u; }
    /// Arms unit `u`: from now on its swap sites jump to the loop entries whose
    /// addresses `table` holds, by site number. Does nothing if `u` is out of range.
    ///
    /// The page must have the eager layout, which is not checked. Everything a site can
    /// reach through `table` must already be linked and visible to every core. `table`
    /// is kept, and must stay valid and unchanged for as long as the unit's tier-0 code
    /// can run. It must not be null, because a null `table` leaves the unit unarmed.
    /// The store is a release store. It is meant to be made once for each unit.
    ///
    /// Each entry must have been made from the same loop as its site, with the same
    /// values in the same order. This is not checked here. `LoopSwapFacts` in
    /// `EcoObjectLowering.h` is the means to check it.
    void arm(uint32_t u, const uint64_t *table);
    /// Returns whether unit `u` is armed. Always false in the lazy layout, and for a
    /// unit out of range. The load is relaxed, so a true result does not make
    /// the table's contents visible to the caller.
    bool armed(uint32_t u) const;
    /// Returns how many jumps to loop entries the swap sites of unit `u` have made, in
    /// either layout, or 0 for a unit without words. The load is relaxed, so the
    /// count can be out of date while the program runs.
    uint64_t transfers(uint32_t u) const;

    // Mostly for the lazy layout. `units`, `start` and `bytes` serve both.

    /// Returns the address of the requests word, the value of the symbol
    /// `kSwapRequestsName`. It means nothing in the eager layout.
    uint64_t requestsAddress() const { return base_ + 8ull * areaWords_; }
    /// Returns the address of the wait word, the value of the symbol `kSwapWaitName`. It
    /// means nothing in the eager layout.
    uint64_t waitAddress() const { return base_ + 8ull * areaWords_ + 8; }
    /// Returns the address of the region of unit `u`, which is that of its transfers
    /// word and the value of the unit's `kSwapWordPrefix` symbol in the lazy layout. The
    /// unit must have a region: `loopWords(u)` must not be 0.
    uint64_t regionAddress(uint32_t u) const { return base_ + 8ull * regionWord_[u]; }
    /// Returns the number of loop words of unit `u`. It is 0 for a unit without a region
    /// or out of range, and in the eager layout.
    uint32_t loopWords(uint32_t u) const { return u < loopWords_.size() ? loopWords_[u] : 0; }
    /// Returns the address of loop word `k` of unit `u`. `k` must be less than
    /// `loopWords(u)`.
    uint64_t loopWordAddress(uint32_t u, uint32_t k) const { return regionAddress(u) + 8ull * (1 + k); }
    /// Wants site `k` of unit `u`: sets its loop word to `countdown`, the number of
    /// passes over the loop's back edges after which the site makes its request.
    ///
    /// Does nothing if there is no such loop word, or if `countdown` is not between 1 and
    /// `kLoopWordNever - 1`. The store is relaxed. The site changes the word from then on,
    /// so the word must not be written again until its request has been seen.
    void wantLoop(uint32_t u, uint32_t k, uint64_t countdown);
    /// Arms site `k` of unit `u`: from now on it jumps to the loop entry at `address`.
    /// Does nothing if there is no such loop word.
    ///
    /// `address` must be at least `kLoopWordLimit`, because smaller values have other
    /// meanings. A smaller one fails an assertion, or is ignored in a build without
    /// assertions. The entry and all it can reach must already be linked and visible to
    /// every core, and the site's request must have been seen. The store is a release
    /// store.
    ///
    /// The entry must have been made from the same loop as the site, with the same values
    /// in the same order. This is not checked here. `LoopSwapFacts` in
    /// `EcoObjectLowering.h` is the means to check it.
    void armLoop(uint32_t u, uint32_t k, uint64_t address);
    /// Tells site `k` of unit `u`, which is waiting after its request, that no entry will
    /// come. It then goes on in tier-0 code. Does nothing if there is no such loop word.
    /// The store is relaxed.
    void neverLoop(uint32_t u, uint32_t k);
    /// Returns the value of loop word `k` of unit `u`, read with a relaxed load, or 0 if
    /// there is no such loop word.
    uint64_t loopWord(uint32_t u, uint32_t k) const;
    /// Returns how many requests the program's sites have made, or 0 in the eager layout.
    ///
    /// A site stores 0 in its loop word before it adds to the count. The load here is an
    /// acquire load, so that a loop word read afterwards shows the 0 of a request that is
    /// in the count. The site's two stores are not atomic, so this also relies on the
    /// compiler emitting them in that order and on the processor keeping it, as x86-64
    /// does.
    uint64_t requests() const;
    /// Sets whether a site that makes a request waits in place until it is answered by
    /// `armLoop` or `neverLoop`. Does nothing in the eager layout.
    ///
    /// Call it only before the program's `main` starts, and turn waiting on only if
    /// something will answer every request: a site that gets no answer waits for ever.
    void setWait(bool on);
    /// Returns the number of units the page was created for, those without words
    /// included.
    uint32_t units() const { return units_; }
    /// Returns the address of the first byte of the page.
    uint64_t start() const { return base_; }
    /// Returns the size of the memory in bytes, a whole number of memory pages.
    uint64_t bytes() const { return bytes_; }

private:
    /// Creates an object without memory, for `create` and `createLazy` to fill in.
    SwapPage() = default;
    uint64_t base_ = 0, bytes_ = 0;
    uint32_t units_ = 0, areaWords_ = 0;
    bool lazy_ = false;
    /// The index in the page of the first word of each unit's region, or 0 for a unit
    /// without one. Empty in the eager layout.
    std::vector<uint64_t> regionWord_;
    std::vector<uint32_t> loopWords_;    ///< By unit. Empty in the eager layout.
};

/// The list of swap sites that have been wanted and whose requests have not been seen
/// yet, with the means to find those that have made one.
///
/// A site is on the list from `add` until a `scan` returns it, so each `add` leads to
/// at most one report. A lock guards the list, so `add`, `scan` and `wanted` may be
/// called from several threads at once.
///
/// The scanner keeps a reference to its page, which must outlive it.
class LoopRequestScanner {
public:
    /// A swap site, named by its unit and its number `k` in the unit, which is also the
    /// number of its loop word. `id` is the caller's own number for the site, which the
    /// scanner does not use.
    struct Site {
        uint32_t unit = 0, k = 0, id = 0;
    };
    /// Creates a scanner with an empty list for the sites of `page`, which must have the
    /// lazy layout.
    explicit LoopRequestScanner(const SwapPage &page) : page_(page) {}
    /// Puts `site` on the list. `SwapPage::wantLoop` must have set its loop word first:
    /// the scanner takes a word that is still 0, or that does not exist, for a request.
    void add(const Site &site);
    /// Returns the sites on the list that have made their request, in the order they were
    /// added, and takes them off the list.
    ///
    /// The loop words are read only if the requests word has changed or a site was added
    /// since they were last read. With `always` they are read in any case.
    std::vector<Site> scan(bool always = false);
    /// Returns the number of sites on the list.
    size_t wanted() const;

private:
    const SwapPage &page_;   ///< Not owned. It must outlive this object.
    /// Guards every member below. Mutable so that `wanted` can lock it.
    mutable std::mutex mutex_;
    std::vector<Site> list_;
    uint64_t last_ = 0;    ///< The requests word when the loop words were last read.
    bool added_ = false;   ///< Whether a site was added since then.
};

} // namespace eco::jit

#endif // ECO_JIT_LOOP_SWAP_PAGE_H
