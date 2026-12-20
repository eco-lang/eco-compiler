//===- EcoLoopSwapPage.h - The swap page of hot loop swapping -------------===//
//
// Hot loop swapping of eco-run's tiering (CGEN_109, HEAP_107; an experiment
// behind a test-host switch, plans/eco-run-tiering-08x5-loop-swapping.md).
//
// The swap page is whole pages of the code slab, readable and writable for
// the whole run, never re-protected by a link and never a GC root:
//
// - the transfer area, `kSwapAreaWords` words, through which a swap site in
//   tier-0 code hands a loop's live-ins to the loop's tier-1 entry
//   (`__eco_swap_area`). Nothing can collect between the first store into it
//   and the last load out of it (HEAP_107), and one mutator runs program code
//   (HEAP_007), so it needs neither a root registration nor a lock;
// - two words per unit (`__eco_swap.<head public name>`): the swap word, 0
//   until the unit's tier-1 object is published with loop entries that match
//   its tier-0 swap sites, then the address of the unit's swap table (the
//   entries' addresses, by site number), written once by `arm`; and the
//   transfers word, which the tier-0 code of a swap site increments.
//
// Under the lazy modes (CGEN_110, HEAP_108,
// plans/eco-run-tiering-11-lazy-loop-entries.md) the page has a second
// layout (`createLazy`): the area, the requests word (`__eco_swap_requests`,
// which a lazy site adds 1 to when it requests its entry), the wait word
// (`__eco_swap_wait`, not 0 only in the wait mode), then one region per unit
// with sites (`__eco_swap.<head public name>`): its transfers word and one
// loop word per possible site. A loop word is 0 (idle), a countdown, the
// `never` value, or the address of the loop's armed entry; the engine writes
// it only to want it (once) and, after the monitor saw its request, to arm it
// or to end its wait (HEAP_108). `LoopRequestScanner` finds the requests.
//
// LLVM-free, as EcoUnitCounters.h is.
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

/**
 * The transfer area and the per-unit swap and transfers words of one run.
 */
class SwapPage {
public:
    // Takes `roundUp(8 x areaWords + 16 x units, page)` bytes from `slab`
    // (`CodeSlab::allocate`: whole pages, readable and writable, zero).
    // Returns null with the slab's exhausted message in `error` when the slab
    // has no room. Call it before any unit is linked.
    static std::unique_ptr<SwapPage> create(CodeSlab &slab, uint32_t units, uint32_t areaWords,
                                            std::string &error);
    // The lazy layout (HEAP_108): the area, the requests word, the wait word,
    // then for each unit `u` with `wordsPerUnit[u]` > 0 its region, a
    // transfers word and that many loop words (`wordsPerUnit.size()` units).
    // The same slab rules as `create`.
    static std::unique_ptr<SwapPage> createLazy(CodeSlab &slab, uint32_t areaWords,
                                                const std::vector<uint32_t> &wordsPerUnit,
                                                std::string &error);
    // Whether this page has the lazy layout.
    bool lazy() const { return lazy_; }

    // The address of the transfer area (the value of `__eco_swap_area`).
    uint64_t areaAddress() const { return base_; }
    // The address of unit `u`'s swap word (the value of its `__eco_swap.`
    // symbol); its transfers word is the next word.
    uint64_t wordAddress(uint32_t u) const { return base_ + 8ull * areaWords_ + 16ull * u; }
    // Stores `table`, the address of unit `u`'s swap table, into its swap
    // word (one release store). Once per unit, by the thread that published
    // the unit's tier-1 object, after everything a swap site will reach is
    // linked and visible to every core (HEAP_107).
    void arm(uint32_t u, const uint64_t *table);
    // Relaxed reads, any thread: whether unit `u` is armed (the eager
    // layout; false under the lazy one), and how many transfers its swap
    // sites took (either layout).
    bool armed(uint32_t u) const;
    uint64_t transfers(uint32_t u) const;

    // The lazy layout only. The addresses of the requests and wait words; of
    // unit `u`'s region (its transfers word: the value of its `__eco_swap.`
    // symbol); and of its loop word `k`. `loopWords(u)` is the number of
    // loop words of unit `u` (0 without a region).
    uint64_t requestsAddress() const { return base_ + 8ull * areaWords_; }
    uint64_t waitAddress() const { return base_ + 8ull * areaWords_ + 8; }
    uint64_t regionAddress(uint32_t u) const { return base_ + 8ull * regionWord_[u]; }
    uint32_t loopWords(uint32_t u) const { return u < loopWords_.size() ? loopWords_[u] : 0; }
    uint64_t loopWordAddress(uint32_t u, uint32_t k) const { return regionAddress(u) + 8ull * (1 + k); }
    // The engine's stores into loop word `k` of unit `u` (HEAP_108): the want
    // (a countdown in [1, kLoopWordNever), relaxed), the arm (the entry's
    // address, at least kLoopWordLimit, one release store) and the end of a
    // wait (kLoopWordNever, relaxed). Out of range: nothing.
    void wantLoop(uint32_t u, uint32_t k, uint64_t countdown);
    void armLoop(uint32_t u, uint32_t k, uint64_t address);
    void neverLoop(uint32_t u, uint32_t k);
    // A relaxed read of loop word `k` of unit `u` (0 out of range).
    uint64_t loopWord(uint32_t u, uint32_t k) const;
    // An acquire read of the requests word: a site's request (its loop word
    // stored 0 before the add) is visible after it.
    uint64_t requests() const;
    // Sets the wait word (the wait mode): before main only.
    void setWait(bool on);
    uint32_t units() const { return units_; }
    uint64_t start() const { return base_; }
    uint64_t bytes() const { return bytes_; }

private:
    SwapPage() = default;
    uint64_t base_ = 0, bytes_ = 0;
    uint32_t units_ = 0, areaWords_ = 0;
    bool lazy_ = false;
    std::vector<uint64_t> regionWord_;   // lazy: the word index of each unit's region
    std::vector<uint32_t> loopWords_;    // lazy: its loop words
};

/**
 * The monitor's side of the lazy request path (HEAP_108): the sites the
 * engine wanted and has not seen requested. `add` is called after the
 * site's want store; `scan`, on the monitor thread after each round, reads
 * the requests word and, when it changed since the last scan (or a site was
 * added since), each wanted site's loop word: a word that reads 0 is a
 * request, and the site leaves the list. Each site is returned once.
 */
class LoopRequestScanner {
public:
    struct Site {
        uint32_t unit = 0, k = 0, id = 0;   // the unit, its site number, the site id
    };
    explicit LoopRequestScanner(const SwapPage &page) : page_(page) {}
    void add(const Site &site);
    // The sites seen requested since the last scan; with `always`, the words
    // are read whether the requests word changed or not.
    std::vector<Site> scan(bool always = false);
    // How many sites are wanted and not yet seen.
    size_t wanted() const;

private:
    const SwapPage &page_;
    mutable std::mutex mutex_;
    std::vector<Site> list_;
    uint64_t last_ = 0;
    bool added_ = false;
};

} // namespace eco::jit

#endif // ECO_JIT_LOOP_SWAP_PAGE_H
