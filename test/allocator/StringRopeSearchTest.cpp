// Tests of searching Strings that are ropes.
//
// A rope is a String made of two others, so its units (UTF-16 code units) lie in many separate leaves. A search that
// reads it leaf by leaf can lose or repeat a match that crosses from one leaf to the next, or report it at the wrong
// index, and only for some layouts of the leaves. A search may also read a flat copy of the rope from a cache, and
// then a stale or misfiled copy would give wrong answers or be made again at every search. These tests look for both
// kinds of fault.
//
// Apart from two tests of the cache, which use fixed ropes of two leaves, the tests draw their texts and needles
// pseudo-randomly from fixed seeds based on `kSeed`, so each run of the same build on the same machine makes the same
// cases. The alphabet is small, so that matches are many and often cross leaves. `buildHay` makes ropes of 2 to 96
// leaves, of every form that is not a rope, joined as a left spine, a right spine or a balanced tree. A spine can be
// higher than 63, where the height stored in a rope stops counting. The two tests of long ropes join leaves in the same
// three shapes, until there are at least 4,096 units. In all these random tests the expected results come from the
// text, kept as a `std::u16string`; those of the searches are what `naive` finds in it.
//
// What the tests establish:
//
// - `forEachSegmentFrom` gives exactly the units of a range of a rope, for 8,000 ranges, and stops after the first
//   segment if the callback returns false.
// - `forEachUnitMatchSegmented` finds the matches that `naive` finds in a rope, in 100,000 cases, overlapping or not,
//   some of them stopped after 1 to 3 matches.
// - `forEachUnitMatch` does so in one run of units, in 200,000 cases, with bytes and UTF-16 units on either side
//   wherever the text allows it. On x86-64 a further 40,000 cases run with each search kernel that the CPU supports.
// - `contains`, `indexes`, `split`, `startsWith`, `endsWith` and `slice` give the right result on ropes.
// - `eco_string_flat` returns the same copy again for ropes in its cache, also after a minor and a major collection.
//   After a fourth and a fifth rope are flattened, the copy of the rope that was added first, which is also the least
//   recently used, is no longer found.
// - The searches and affix tests are right on ropes of 4,096 units or more, which may be searched through a flat copy,
//   and the cache holds such a copy once the rope has been searched repeatedly.
// - A flat copy is found again when the allocation of the copy itself moved the rope.
//
// Among what is not tested: an empty needle, null operands, a rope too long to be copied for a search (over 8 Mi
// units), the limit on the bytes that the cache holds, and a surrogate pair divided between two leaves of a haystack.
// The tests that need a cached copy check that there is one, but none checks that a search read it.

#include "StringRopeSearchTest.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "../../runtime/src/allocator/NurserySpace.hpp"
#include "TestHelpers.hpp"
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;

// Declared, with their contracts, in RuntimeExports.h.
extern "C" Elm::HPtr eco_string_flat(Elm::HPtr s);
extern "C" uint64_t eco_string_flat_cached(uint64_t rope);

namespace {

/// The base of the seeds, to which most tests add an offset. The messages of most random cases give the sum.
constexpr uint64_t kSeed = 0x5eed2026113000ULL;

/// A fixed set of heap words that the collector keeps alive and corrects when it moves their objects, so that a test
/// can hold Strings across allocations and refer to each by its slot number.
///
/// All `kMax` slots are rooted on the calling thread's shadow stack from construction to destruction, so a pool must be
/// made after the heap is initialized, and pools and other root guards must be destroyed in the reverse of the order
/// they were made in. It cannot be copied or moved, because the collector holds the address of `slot`.
struct RootedPool {
    /// The number of slots, more than any round of these tests is expected to use.
    static constexpr unsigned kMax = 1024;
    HPointer slot[kMax];  ///< The words. A slot not in use holds the Empty constant.
    unsigned used = 0;
    EcoRootMark mark;  ///< The state of the shadow stacks before the slots were rooted.
    /// Makes an empty pool and roots its slots.
    RootedPool() {
        for (auto& s : slot) s = alloc::emptyString();
        mark = ecoRootMark();
        ecoRootRangePush(slot, kMax, ~0ULL);
    }
    ~RootedPool() { ecoRootRelease(mark); }
    RootedPool(const RootedPool&) = delete;
    RootedPool& operator=(const RootedPool&) = delete;
    /// Stores `h` in the next free slot and returns the slot's number. Throws, failing the test, if the pool is full.
    unsigned put(HPointer h) {
        if (used >= kMax) TEST_FAIL("RootedPool full");
        slot[used] = h;
        return used++;
    }
    /// Frees all the slots, so that the pool no longer keeps their objects alive.
    void reset() {
        for (unsigned i = 0; i < used; ++i) slot[i] = alloc::emptyString();
        used = 0;
    }
};

/// Returns the address of the object `hp` refers to, or null for an embedded constant such as the empty String, which
/// is how `StringOps` takes one. The address is stale after the next GC point.
void* rz(HPointer hp) {
    if (alloc::isConstant(hp)) return nullptr;
    return Allocator::instance().resolve(hp);
}

/// Returns whether every unit of `s` is below 0x80.
bool isAscii(const std::u16string& s) {
    for (char16_t c : s)
        if (c >= 0x80) return false;
    return true;
}

/// Returns the units of `s` as one byte each. That is the same text only if `isAscii(s)`; the high byte of any other
/// unit is lost.
std::string bytesOf(const std::u16string& s) {
    std::string b;
    for (char16_t c : s) b.push_back(static_cast<char>(c));
    return b;
}

/// Returns the indexes at which `n` occurs in `h`, in increasing order and at most `limit` of them, by comparing at one
/// position after another. This is the expected result of the searches under test.
///
/// After a match the search goes on one unit later if `overlapping`, and otherwise at the end of the match. An empty
/// `n` has no matches.
std::vector<size_t> naive(const std::u16string& h, const std::u16string& n, bool overlapping, size_t limit = SIZE_MAX) {
    std::vector<size_t> out;
    if (n.empty() || n.size() > h.size()) return out;
    size_t i = 0;
    while (i + n.size() <= h.size() && out.size() < limit) {
        if (h.compare(i, n.size(), n) == 0) {
            out.push_back(i);
            i += overlapping ? 1 : n.size();
        } else {
            ++i;
        }
    }
    return out;
}

/// A source of pseudo-random choices and texts. The seed decides everything that it returns.
struct Gen {
    std::mt19937_64 rng;
    /// Starts the sequence that belongs to `seed`.
    explicit Gen(uint64_t seed) : rng(seed) {}
    /// Returns a number from 0 to `n - 1`. `n` must not be 0.
    size_t below(size_t n) { return static_cast<size_t>(rng() % n); }
    /// Returns true in about `pct` of 100 calls.
    bool chance(unsigned pct) { return below(100) < pct; }

    /// Returns a text of `len` units drawn from `a`, `b` and `c`, and if `wide` also from `é` and one surrogate pair.
    /// Where only one unit is left for a pair, the text ends with its high surrogate alone. No text begins with a low
    /// surrogate.
    std::u16string piece(size_t len, bool wide) {
        std::u16string s;
        while (s.size() < len) {
            size_t r = below(wide ? 10 : 8);
            if (r < 4) s.push_back(u'a');
            else if (r < 6) s.push_back(u'b');
            else if (r < 8) s.push_back(u'c');
            else if (r == 8) s.push_back(u'é');
            else {
                s.push_back(0xD83D);
                if (s.size() < len) s.push_back(0xDE00);
            }
        }
        return s;
    }
};

/// Returns a String holding `c`, which must not be empty, in a form chosen at random: a UTF-16 String or a slice of
/// one, or, if `c` is ASCII, also a UTF-8 leaf or a view of UTF-8 bytes.
///
/// The base of a slice or a view has other characters on both sides of `c`, so reading outside the range gives a wrong
/// text. The base takes a slot of `pool`. The result is not rooted. A GC point.
HPointer buildLeaf(Gen& g, RootedPool& pool, const std::u16string& c) {
    const bool ascii = isAscii(c);
    const size_t kind = g.below(ascii ? 4 : 2);
    switch (kind) {
        case 0:
            return alloc::allocString(c);
        case 1: {
            std::u16string base = std::u16string(3, u'#') + c + std::u16string(2, u'~');
            unsigned s = pool.put(alloc::allocString(base));
            return StringOps::makeSlice(pool.slot[s], 3, static_cast<u32>(c.size()));
        }
        case 2: {
            std::string b = bytesOf(c);
            return StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(b.data()),
                                                    static_cast<u32>(b.size()));
        }
        default: {
            std::string b = "##" + bytesOf(c) + "~";
            unsigned s = pool.put(alloc::allocByteBuffer(reinterpret_cast<const u8*>(b.data()), b.size()));
            return StringOps::makeUtf8View(pool.slot[s], 2, static_cast<u32>(c.size()));
        }
    }
}

/// Builds a rope that joins the Strings in the slots `leaves` of `pool`, in that order, and returns its slot. The shape
/// is chosen at random: a left spine, a right spine or a balanced tree.
///
/// `leaves` must not be empty. If it has one slot, that slot is returned and there is no rope. Each rope inside the
/// result takes a slot too. A GC point.
unsigned buildTree(Gen& g, RootedPool& pool, std::vector<unsigned> leaves) {
    const size_t shape = g.below(3);
    if (shape == 0) {
        unsigned acc = leaves[0];
        for (size_t i = 1; i < leaves.size(); ++i)
            acc = pool.put(StringOps::makeRope(pool.slot[acc], pool.slot[leaves[i]]));
        return acc;
    }
    if (shape == 1) {
        unsigned acc = leaves.back();
        for (size_t i = leaves.size() - 1; i-- > 0;)
            acc = pool.put(StringOps::makeRope(pool.slot[leaves[i]], pool.slot[acc]));
        return acc;
    }
    while (leaves.size() > 1) {
        std::vector<unsigned> next;
        for (size_t i = 0; i + 1 < leaves.size(); i += 2)
            next.push_back(pool.put(StringOps::makeRope(pool.slot[leaves[i]], pool.slot[leaves[i + 1]])));
        if (leaves.size() % 2) next.push_back(leaves.back());
        leaves.swap(next);
    }
    return leaves[0];
}

/// A haystack: the pool slot of a rope, and the text that the rope should hold.
struct Hay {
    unsigned slot;
    std::u16string text;
};

/// Builds a random rope of 2 to 96 leaves, which with their bases and the ropes joining them take slots of `pool`.
///
/// Most leaves have 1 to 127 units, about a quarter of them just one, so some are shorter than a needle. In about 2
/// of 100 ropes one leaf has 4,200 units. A GC point.
Hay buildHay(Gen& g, RootedPool& pool) {
    const size_t nLeaves = 2 + g.below(95);
    const bool large = g.chance(2);
    std::u16string text;
    std::vector<unsigned> leaves;
    for (size_t i = 0; i < nLeaves; ++i) {
        size_t len;
        if (large && i == nLeaves / 2) len = 4200;  // Long enough for a large String, if the leaf is UTF-16.
        else if (g.chance(25)) len = 1;
        else if (g.chance(25)) len = 2 + g.below(6);
        else len = 8 + g.below(120);
        std::u16string c = g.piece(len, g.chance(30));
        text += c;
        leaves.push_back(pool.put(buildLeaf(g, pool, c)));
    }
    return Hay{buildTree(g, pool, leaves), text};
}

/// Returns the text of a needle for `text`, which must not be empty.
///
/// It is usually 1 to 8 units of `text`, sometimes 200, or all of `text` if that is shorter. About 15 in 100 of those
/// have their last unit changed, so that they often do not occur. One needle in ten is instead `aa` or `aba`, which can
/// overlap themselves. A needle may begin or end inside a surrogate pair.
std::u16string needleText(Gen& g, const std::u16string& text) {
    if (g.chance(10)) return g.chance(50) ? u"aa" : u"aba";
    size_t len = g.chance(5) ? 200 : 1 + g.below(8);
    if (len > text.size()) len = text.size();
    size_t off = g.below(text.size() - len + 1);
    std::u16string n = text.substr(off, len);
    if (g.chance(15)) n.back() = (n.back() == u'a') ? u'b' : u'a';
    return n;
}

/// Returns a String holding `n`, which must not be empty: usually as `buildLeaf` makes it, and sometimes, if `n` has at
/// least 2 units, as a rope of two leaves. The parts take slots of `pool`. The result is not rooted. A GC point.
HPointer buildNeedle(Gen& g, RootedPool& pool, const std::u16string& n) {
    if (n.size() >= 2 && g.chance(15)) {
        size_t cut = 1 + g.below(n.size() - 1);
        unsigned a = pool.put(buildLeaf(g, pool, n.substr(0, cut)));
        unsigned b = pool.put(buildLeaf(g, pool, n.substr(cut)));
        return StringOps::makeRope(pool.slot[a], pool.slot[b]);
    }
    return buildLeaf(g, pool, n);
}

/// Returns `v` as text for a failure message: its first 12 numbers, and its length if there are more.
std::string show(const std::vector<size_t>& v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size() && i < 12; ++i) s += (i ? "," : "") + std::to_string(v[i]);
    if (v.size() > 12) s += ",...(" + std::to_string(v.size()) + ")";
    return s + "]";
}

/// Checks that the segments `forEachSegmentFrom` gives for a random range of a rope, joined, are the units of that
/// range of the text, for 40 ranges, some of them empty, in each of 200 ropes. How the units are divided into segments
/// is not checked.
///
/// Checks too that a walk of the whole rope whose callback returns false makes one call and returns false.
void test_segment_walk_from() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Gen g(kSeed);
    RootedPool pool;
    for (int round = 0; round < 200; ++round) {
        pool.reset();
        Hay hay = buildHay(g, pool);
        const size_t n = hay.text.size();
        for (int k = 0; k < 40; ++k) {
            size_t off = g.below(n + 1);
            size_t len = g.below(n - off + 1);
            std::u16string got;
            StringOps::forEachSegmentFrom(
                rz(pool.slot[hay.slot]), off, len,
                [&](const u16* p, size_t m) { got.append(reinterpret_cast<const char16_t*>(p), m); },
                [&](const u8* p, size_t m) {
                    for (size_t i = 0; i < m; ++i) got.push_back(p[i]);
                });
            if (got != hay.text.substr(off, len))
                TEST_FAIL("forEachSegmentFrom: round " + std::to_string(round) + " off " + std::to_string(off) +
                          " len " + std::to_string(len) + " gave " + std::to_string(got.size()) + " units, wrong");
        }
        int calls = 0;
        bool all = StringOps::forEachSegmentFrom(
            rz(pool.slot[hay.slot]), 0, n, [&](const u16*, size_t) { return ++calls < 1; },
            [&](const u8*, size_t) { return ++calls < 1; });
        if (all || calls != 1) TEST_FAIL("forEachSegmentFrom: early stop did not stop after the first segment");
    }
}

/// Checks that `forEachUnitMatchSegmented` reports the indexes that `naive` finds, in 100,000 cases: 50 needles in
/// each of 2,000 ropes. About half the searches are overlapping. In about a fifth, the callback stops the search after
/// 1 to 3 matches, if there are that many.
void test_segmented_search_differential() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Gen g(kSeed + 1);
    RootedPool pool;
    size_t cases = 0;
    for (int round = 0; cases < 100000; ++round) {
        pool.reset();
        Hay hay = buildHay(g, pool);
        for (int k = 0; k < 50; ++k, ++cases) {
            std::u16string nt = needleText(g, hay.text);
            unsigned ns = pool.put(buildNeedle(g, pool, nt));
            const bool overlapping = g.chance(50);
            const size_t limit = g.chance(20) ? 1 + g.below(3) : SIZE_MAX;
            std::vector<size_t> want = naive(hay.text, nt, overlapping, limit);
            std::vector<size_t> got;
            {
                StringOps::NeedleRun nd(rz(pool.slot[ns]));
                StringOps::forEachUnitMatchSegmented(rz(pool.slot[hay.slot]), nd.run, overlapping, [&](size_t i) {
                    got.push_back(i);
                    return got.size() < limit;
                });
            }
            if (got != want)
                TEST_FAIL("forEachUnitMatchSegmented (seed " + std::to_string(kSeed + 1) + ", round " +
                          std::to_string(round) + ", case " + std::to_string(k) + ", needle length " +
                          std::to_string(nt.size()) + (overlapping ? ", overlapping" : "") + "): got " +
                          show(got) + ", want " + show(want));
        }
    }
    std::cout << "    segmented search: " << cases << " cases\n";
}

/// Checks that `forEachUnitMatch` reports the indexes that `naive` finds, in `total` cases from `seed`, rounded up to a
/// multiple of 20. It uses no Elm heap.
///
/// Each text has 0 to `maxText - 1` units and gets 20 needles of 1 to 40 units, most of them drawn from it. About half
/// the searches are overlapping, and in about a fifth the callback stops the search after 1 to 3 matches, if there are
/// that many. Each case searches the text as UTF-16 units and, if it is ASCII, as bytes too, for the needle as UTF-16
/// units and, if that is ASCII, as bytes too. So a needle that is not ASCII is also looked for in bytes.
void runSearchDifferential(uint64_t seed, size_t maxText, size_t total) {
    Gen g(seed);
    size_t cases = 0;
    for (int round = 0; cases < total; ++round) {
        const bool wide = g.chance(50);
        std::u16string text = g.piece(g.below(maxText), wide);
        for (int k = 0; k < 20; ++k, ++cases) {
            std::u16string nt;
            const size_t len = 1 + (g.chance(80) ? g.below(6) : g.below(40));
            if (!text.empty() && g.chance(70)) {
                const size_t at = g.below(text.size());
                nt = text.substr(at, len);
            } else {
                nt = g.piece(len, g.chance(20));
            }
            if (nt.empty()) continue;
            const bool overlapping = g.chance(50);
            const size_t limit = g.chance(20) ? 1 + g.below(3) : SIZE_MAX;
            std::vector<size_t> want = naive(text, nt, overlapping, limit);
            std::vector<size_t> got;
            auto onMatch = [&](size_t i) {
                got.push_back(i);
                return got.size() < limit;
            };
            const std::string hb = bytesOf(text), nb = bytesOf(nt);
            const auto* hw = reinterpret_cast<const u16*>(text.data());
            const auto* nw = reinterpret_cast<const u16*>(nt.data());
            const auto* h8 = reinterpret_cast<const u8*>(hb.data());
            const auto* n8 = reinterpret_cast<const u8*>(nb.data());
            const bool hAscii = isAscii(text), nAscii = isAscii(nt);
            auto check = [&](const char* forms) {
                if (got != want)
                    TEST_FAIL(std::string("forEachUnitMatch ") + forms + " (seed " + std::to_string(seed) +
                              ", round " + std::to_string(round) + ", case " + std::to_string(k) +
                              ", needle length " + std::to_string(nt.size()) +
                              (overlapping ? ", overlapping" : "") + "): got " + show(got) + ", want " + show(want));
                got.clear();
            };
            StringOps::forEachUnitMatch(hw, text.size(), nw, nt.size(), overlapping, onMatch);
            check("u16 in u16");
            if (nAscii) {
                StringOps::forEachUnitMatch(hw, text.size(), n8, nt.size(), overlapping, onMatch);
                check("u8 in u16");
            }
            if (hAscii) {
                StringOps::forEachUnitMatch(h8, text.size(), nw, nt.size(), overlapping, onMatch);
                check("u16 in u8");
            }
            if (hAscii && nAscii) {
                StringOps::forEachUnitMatch(h8, text.size(), n8, nt.size(), overlapping, onMatch);
                check("u8 in u8");
            }
        }
    }
    std::cout << "    run search: " << cases << " cases\n";
}

/// Checks `forEachUnitMatch` as `runSearchDifferential` describes, in 200,000 cases on texts of up to 300 units. That
/// is several of the blocks that the vector search tests at a time, so matches can fall inside a block, across the
/// edge of one, and in the positions after the last. On x86-64 the search kernel is the one that the process has
/// chosen.
void test_run_search_differential() { G1SyntheticHeapScope g1Synthetic;
    runSearchDifferential(kSeed + 3, 301, 200000);
}

#ifdef ECO_UNIT_SEARCH_DISPATCH
/// Checks `forEachUnitMatch` as `runSearchDifferential` describes with each level of search kernel that this CPU
/// supports (SSE2, AVX2, AVX-512), in 40,000 cases each on texts of up to 1,200 units. A level that is not supported
/// is skipped without a message. The test exists only on x86-64, where the kernels do.
///
/// If a case fails, the kernel it was using stays in force for later tests.
void test_search_tiers() { G1SyntheticHeapScope g1Synthetic;
    using StringOps::unit_search::Tier;
    const Tier saved = StringOps::unit_search::currentTier();
    int run = 0;
    for (Tier t : {Tier::Sse2, Tier::Avx2, Tier::Avx512}) {
        if (!StringOps::unit_search::tierSupported(t)) continue;
        StringOps::unit_search::forceTierForTesting(t);
        runSearchDifferential(kSeed + 7 + static_cast<uint64_t>(t), 1201, 40000);
        ++run;
    }
    StringOps::unit_search::forceTierForTesting(saved);
    TEST_ASSERT(run >= 1);
}
#endif

/// Returns the elements of the Elm list of Ints `list`, whether they are stored raw or boxed.
std::vector<i64> intList(HPointer list) {
    std::vector<i64> out;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        Unboxable u = c.current();
        if (c.currentKind() == 1) out.push_back(u.i);
        else out.push_back(static_cast<ElmInt*>(Allocator::instance().resolve(u.p))->value);
    }
    return out;
}

/// Returns the texts of the elements of the Elm list of Strings `list`.
std::vector<std::u16string> stringList(HPointer list) {
    std::vector<std::u16string> out;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        HPointer p = c.current().p;
        out.push_back(alloc::isConstant(p) ? std::u16string() : StringOps::toStdU16String(rz(p)));
    }
    return out;
}

/// Checks `contains`, `indexes`, `split`, `startsWith`, `endsWith` and `slice` against the text, with 20 needles in
/// each of 400 ropes. The needle is also the separator for `split`.
///
/// The affixes are the first and the last 1 to 300 units of the text. In about 40 of 100 cases both are spoiled by
/// changing one unit, the last of the prefix and the first of the suffix, and neither may then match. Each case takes
/// two slices, one of at most 128 units and one of any length. Most of the ropes are too short for a search to use a
/// flat copy.
void test_operations_on_ropes() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Gen g(kSeed + 2);
    RootedPool pool;
    for (int round = 0; round < 400; ++round) {
        pool.reset();
        Hay hay = buildHay(g, pool);
        const std::u16string& t = hay.text;
        auto where = [&](const char* op, int k) {
            return std::string(op) + " (seed " + std::to_string(kSeed + 2) + ", round " + std::to_string(round) +
                   ", case " + std::to_string(k) + ")";
        };
        for (int k = 0; k < 20; ++k) {
            std::u16string nt = needleText(g, t);
            unsigned ns = pool.put(buildNeedle(g, pool, nt));
            if (StringOps::contains(rz(pool.slot[ns]), rz(pool.slot[hay.slot])) != !naive(t, nt, false, 1).empty())
                TEST_FAIL(where("contains", k));

            std::vector<size_t> want = naive(t, nt, false);
            std::vector<i64> got = intList(StringOps::indexes(rz(pool.slot[ns]), rz(pool.slot[hay.slot])));
            if (got != std::vector<i64>(want.begin(), want.end())) TEST_FAIL(where("indexes", k));

            HPointer parts = StringOps::split(rz(pool.slot[ns]), rz(pool.slot[hay.slot]));
            unsigned ps = pool.put(parts);
            std::vector<std::u16string> wantParts;
            size_t start = 0;
            for (size_t i : want) {
                wantParts.push_back(t.substr(start, i - start));
                start = i + nt.size();
            }
            wantParts.push_back(t.substr(start));
            if (stringList(pool.slot[ps]) != wantParts) TEST_FAIL(where("split", k));

            size_t m = 1 + g.below(std::min<size_t>(t.size(), 300));
            std::u16string pre = t.substr(0, m), suf = t.substr(t.size() - m);
            const bool spoil = g.chance(40);
            if (spoil) {
                pre.back() = pre.back() == u'a' ? u'b' : u'a';
                suf.front() = suf.front() == u'a' ? u'b' : u'a';
            }
            unsigned pss = pool.put(buildNeedle(g, pool, pre));
            unsigned sss = pool.put(buildNeedle(g, pool, suf));
            if (StringOps::startsWith(rz(pool.slot[pss]), rz(pool.slot[hay.slot])) != !spoil)
                TEST_FAIL(where("startsWith", k));
            if (StringOps::endsWith(rz(pool.slot[sss]), rz(pool.slot[hay.slot])) != !spoil)
                TEST_FAIL(where("endsWith", k));

            // `slice` copies a short part of a rope with `forEachSegmentFrom`, and cuts a longer part from the rope's
            // children.
            for (size_t r = 0; r < 2; ++r) {
                size_t a = g.below(t.size() + 1);
                size_t len = r == 0 ? g.below(129) : g.below(t.size() - a + 1);
                size_t b = std::min(t.size(), a + len);
                unsigned sl = pool.put(StringOps::slice(rz(pool.slot[hay.slot]), static_cast<i64>(a), static_cast<i64>(b)));
                std::u16string got = alloc::isConstant(pool.slot[sl]) ? std::u16string()
                                                                       : StringOps::toStdU16String(rz(pool.slot[sl]));
                if (got != t.substr(a, b - a)) TEST_FAIL(where("slice", k));
            }
        }
    }
}

/// Checks that `eco_string_flat` gives three ropes flattened in turn the same copies each time, and that the copy of
/// one of them, rope 0, is gone after two more ropes are flattened. Rope 0 was added first and is also the least
/// recently used, so the test does not show which of the two decides. Nor does it show that the cache holds four
/// copies, because it does not look for rope 0's copy between the fourth rope and the fifth.
///
/// Three ropes are flattened once, and then again in turn, four times over, with a minor collection after the second
/// time and a major one after the third. Each time a rope must give the copy it gave first, which must not be a rope
/// and must equal its rope. A cache of one entry would make a new copy at every turn. Then a fourth and a fifth rope
/// are flattened, with no collection asked for. The copies of ropes 1 and 2 are still found after the fourth, and that
/// of rope 3 after the fifth. Rope 0, not used since the turns, then gets a new copy, equal to the rope.
void test_flat_cache_alternation() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    constexpr int kRopes = 5;
    HPointer slots[2 * kRopes];
    std::fill(std::begin(slots), std::end(slots), alloc::emptyString());
    auto& rs = alloc.getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(slots, 2 * kRopes, ~0ULL);
    HPointer* ropes = slots;
    HPointer* flats = slots + kRopes;
    for (int i = 0; i < kRopes; ++i) {
        // Ropes 0, 2 and 4 are ASCII, so their copies are UTF-8. `é` makes the copies of 1 and 3 UTF-16.
        std::u16string left(300 + i, static_cast<char16_t>(u'a' + i));
        std::u16string right = i % 2 == 0 ? std::u16string(200, u'z') : std::u16string(200, u'\u00e9');
        HPointer l = alloc::allocString(left);
        HPointer r;
        {
            StackRootGuard g(&l);
            r = alloc::allocString(right);
        }
        {
            StackRootGuard g(&l, &r);
            ropes[i] = StringOps::makeRope(l, r);
        }
        TEST_ASSERT(StringOps::isRope(Allocator::resolveFast(ropes[i])));
    }
    auto flat = [&](int i) { return eco_string_flat(HPtr::fromBits(hpBits(ropes[i]))).toHPointer(); };
    auto same = [&](HPointer a, HPointer b) { return hpBits(a) == hpBits(b); };
    for (int i = 0; i < 3; ++i) flats[i] = flat(i);
    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 3; ++i) TEST_ASSERT(same(flat(i), flats[i]));
        if (round == 1) alloc.minorGC();
        if (round == 2) alloc.majorGC();
    }
    for (int i = 0; i < 3; ++i) {
        TEST_ASSERT(!StringOps::isRope(Allocator::resolveFast(flats[i])));
        TEST_ASSERT(StringOps::equal(Allocator::resolveFast(flats[i]), Allocator::resolveFast(ropes[i])));
    }
    // Rope 3 takes the last free entry. Rope 0 is then the least recently used, and still is when rope 4 comes.
    flats[3] = flat(3);
    TEST_ASSERT(same(flat(1), flats[1]));
    TEST_ASSERT(same(flat(2), flats[2]));
    flats[4] = flat(4);
    TEST_ASSERT(same(flat(3), flats[3]));
    // `flats` still roots the first copy of rope 0, so a new copy cannot have its address.
    HPointer again = flat(0);
    TEST_ASSERT(!same(again, flats[0]));
    TEST_ASSERT(StringOps::equal(Allocator::resolveFast(again), Allocator::resolveFast(ropes[0])));
    rs.restoreStackRangePoint(saved);
}

/// Checks `indexes`, `contains` and `split` against the text on 60 ropes of at least 4,096 units, each searched for 6
/// needles. If the cache has no copy of such a rope, `indexes` and `split` usually search it in place at first. If one
/// of them is then given it again, before another such rope and before a collection moves it, it makes a copy.
/// `contains` uses a copy only if the cache has one.
///
/// From the second needle on, the cache must hold a copy of the rope after `indexes`. A minor collection runs in the
/// fourth round of searches. The next check of the cache does not show that the copy survived it, because the searches
/// between can make another. After each needle the rope must still hold its text. In every third rope some leaves
/// have `é` and surrogate pairs, so that the copy is UTF-16; the others are ASCII.
void test_search_long_ropes_flat_on_repeat() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    Gen g(kSeed + 5);
    RootedPool pool;
    for (int round = 0; round < 60; ++round) {
        pool.reset();
        const bool wide = round % 3 == 2;
        std::u16string t;
        std::vector<unsigned> leaves;
        while (t.size() < 4096 + g.below(4000)) {
            std::u16string c = g.piece(60 + g.below(140), wide && g.chance(30));
            t += c;
            leaves.push_back(pool.put(buildLeaf(g, pool, c)));
        }
        const unsigned hay = buildTree(g, pool, leaves);
        TEST_ASSERT(StringOps::isRope(rz(pool.slot[hay])));
        auto where = [&](const char* op, int k) {
            return std::string(op) + " (seed " + std::to_string(kSeed + 5) + ", round " + std::to_string(round) +
                   ", case " + std::to_string(k) + ")";
        };
        for (int k = 0; k < 6; ++k) {
            std::u16string nt = needleText(g, t);
            unsigned ns = pool.put(buildNeedle(g, pool, nt));
            std::vector<size_t> want = naive(t, nt, false);
            std::vector<i64> got = intList(StringOps::indexes(rz(pool.slot[ns]), rz(pool.slot[hay])));
            if (got != std::vector<i64>(want.begin(), want.end())) TEST_FAIL(where("indexes", k));
            if (k >= 1 && eco_string_flat_cached(hpBits(pool.slot[hay])) == 0) TEST_FAIL(where("cached", k));
            if (k == 3) alloc.minorGC();
            if (StringOps::contains(rz(pool.slot[ns]), rz(pool.slot[hay])) != !want.empty())
                TEST_FAIL(where("contains", k));
            unsigned ps = pool.put(StringOps::split(rz(pool.slot[ns]), rz(pool.slot[hay])));
            std::vector<std::u16string> wantParts;
            size_t start = 0;
            for (size_t i : want) {
                wantParts.push_back(t.substr(start, i - start));
                start = i + nt.size();
            }
            wantParts.push_back(t.substr(start));
            if (stringList(pool.slot[ps]) != wantParts) TEST_FAIL(where("split", k));
            TEST_ASSERT(StringOps::toStdU16String(rz(pool.slot[hay])) == t);
        }
    }
}

/// Checks `startsWith` and `endsWith` against the text on 24 ropes of at least 4,096 units, with 8 pairs of affixes
/// each. If the cache has no copy of such a rope, both usually search it in place at first. If one of them is then
/// given it again, before another such rope and before a collection moves it, it makes a copy.
///
/// After each pair the cache must hold a copy of the rope. A minor collection runs after the third pair, but the next
/// check does not show that the copy survived it, because the fourth pair can make another. After the sixth, four other
/// ropes are flattened, which must evict the copy, and the last two pairs are tested from there. The heap is reset for
/// each rope, so a rope may get the address of one from the heap before, whose copy must not answer for it. Whether an
/// address is used again is not checked.
void test_affix_long_ropes_flat_on_repeat() { G1SyntheticHeapScope g1Synthetic;
    Gen g(kSeed + 7);
    for (int round = 0; round < 24; ++round) {
        auto& alloc = initAllocator();
        RootedPool pool;
        const bool wide = round % 3 == 2;
        // Builds a rope of at least 4,096 units, appends its text to `t`, which must be empty, and returns its slot.
        auto longRope = [&](std::u16string& t) {
            std::vector<unsigned> leaves;
            while (t.size() < 4096 + g.below(4000)) {
                std::u16string c = g.piece(60 + g.below(140), wide && g.chance(30));
                t += c;
                leaves.push_back(pool.put(buildLeaf(g, pool, c)));
            }
            return buildTree(g, pool, leaves);
        };
        std::u16string t;
        const unsigned hay = longRope(t);
        TEST_ASSERT(StringOps::isRope(rz(pool.slot[hay])));
        auto where = [&](const char* op, int k) {
            return std::string(op) + " (seed " + std::to_string(kSeed + 7) + ", round " + std::to_string(round) +
                   ", case " + std::to_string(k) + ")";
        };
        for (int k = 0; k < 8; ++k) {
            const size_t n = 1 + g.below(k % 2 ? 300 : 20);
            std::u16string pre = t.substr(0, n), suf = t.substr(t.size() - n);
            // No text holds `#`. It replaces the unit of each affix that is farthest from that end of the rope.
            if (k % 4 == 3) {
                pre[n - 1] = u'#';
                suf[0] = u'#';
            }
            const unsigned ps = pool.put(buildNeedle(g, pool, pre));
            const unsigned ss = pool.put(buildNeedle(g, pool, suf));
            const bool wantPre = k % 4 != 3, wantSuf = k % 4 != 3;
            if (StringOps::startsWith(rz(pool.slot[ps]), rz(pool.slot[hay])) != wantPre) TEST_FAIL(where("startsWith", k));
            if (StringOps::endsWith(rz(pool.slot[ss]), rz(pool.slot[hay])) != wantSuf) TEST_FAIL(where("endsWith", k));
            // The two tests above came one after the other, so the second made a copy if the cache had none.
            if (eco_string_flat_cached(hpBits(pool.slot[hay])) == 0) TEST_FAIL(where("cached", k));
            if (k == 2) alloc.minorGC();
            if (k == 5) {
                for (int e = 0; e < 4; ++e) {
                    std::u16string other;
                    const unsigned o = longRope(other);
                    (void)pool.put(eco_string_flat(HPtr::fromBits(hpBits(pool.slot[o]))).toHPointer());
                }
                if (eco_string_flat_cached(hpBits(pool.slot[hay])) != 0) TEST_FAIL(where("evicted", k));
            }
        }
        TEST_ASSERT(StringOps::toStdU16String(rz(pool.slot[hay])) == t);
    }
}

/// Checks that `eco_string_flat` finds a rope's copy again when the allocation of that copy collected and moved the
/// rope, once for a UTF-8 copy and once for a UTF-16 one.
///
/// The cache must record the rope by its word after the allocation. Recorded by the word that was passed in, the copy
/// would not be found at the next call, and the next collection would treat as a root a word that no longer names the
/// rope.
///
/// `requestMinor` makes the allocation collect. The test checks that exactly one minor collection ran and that the rope
/// moved, then that flattening the rope again gives the same copy, before and after another minor collection, and that
/// the copy is not a rope and equals the rope.
void test_flat_cache_rope_moved_by_copy() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    NurserySpace* nursery = AllocatorTestAccess::getNursery(alloc);
    TEST_ASSERT(nursery != nullptr);
    for (int wide = 0; wide < 2; ++wide) {
        HPointer slots[2];   // The rope, then its flat copy.
        std::fill(std::begin(slots), std::end(slots), alloc::emptyString());
        auto& rs = alloc.getRootSet();
        size_t saved = rs.stackRangePoint();
        rs.pushStackRootRange(slots, 2, ~0ULL);
        HPointer l = alloc::allocString(std::u16string(300, u'k'));
        HPointer r;
        {
            StackRootGuard g(&l);
            r = alloc::allocString(wide ? std::u16string(200, u'é') : std::u16string(200, u'q'));
        }
        {
            StackRootGuard g(&l, &r);
            slots[0] = StringOps::makeRope(l, r);
        }
        void* before = Allocator::resolveFast(slots[0]);
        TEST_ASSERT(StringOps::isRope(before));
        TEST_ASSERT(NurserySpaceTestAccess::contains(*nursery, before));

        const uint64_t seq0 = nursery->minorSeq();
        TEST_ASSERT(nursery->requestMinor());
        slots[1] = eco_string_flat(HPtr::fromBits(hpBits(slots[0]))).toHPointer();
        TEST_ASSERT(nursery->minorSeq() == seq0 + 1);
        TEST_ASSERT(Allocator::resolveFast(slots[0]) != before);

        TEST_ASSERT(hpBits(eco_string_flat(HPtr::fromBits(hpBits(slots[0]))).toHPointer()) == hpBits(slots[1]));
        alloc.minorGC();
        TEST_ASSERT(hpBits(eco_string_flat(HPtr::fromBits(hpBits(slots[0]))).toHPointer()) == hpBits(slots[1]));
        TEST_ASSERT(!StringOps::isRope(Allocator::resolveFast(slots[1])));
        TEST_ASSERT(StringOps::equal(Allocator::resolveFast(slots[1]), Allocator::resolveFast(slots[0])));
        rs.restoreStackRangePoint(saved);
    }
}

} // namespace

void registerStringRopeSearchTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("forEachSegmentFrom walks exactly the units of a range of a rope, and stops early",
                                test_segment_walk_from));
    suite.add(Testing::TestCase(
        "forEachUnitMatchSegmented finds what a search of the flattened text finds (100,000 cases)",
        test_segmented_search_differential));
    suite.add(Testing::TestCase(
        "forEachUnitMatch finds what a naive search finds, in every pairing of widths (200,000 cases)",
        test_run_search_differential));
#ifdef ECO_UNIT_SEARCH_DISPATCH
    suite.add(Testing::TestCase("forEachUnitMatch agrees with a naive search under every search kernel tier",
                                test_search_tiers));
#endif
    suite.add(Testing::TestCase("contains, indexes, split, startsWith, endsWith and slice on ropes agree with the text",
                                test_operations_on_ropes));
    suite.add(Testing::TestCase("eco_string_flat keeps the last four ropes' flat copies, across collections",
                                test_flat_cache_alternation));
    suite.add(Testing::TestCase("indexes, split and contains on a long rope searched again go through its flat copy, as the text",
                                test_search_long_ropes_flat_on_repeat));
    suite.add(Testing::TestCase("startsWith and endsWith on a long rope tested again go through its flat copy, as the text",
                                test_affix_long_ropes_flat_on_repeat));
    suite.add(Testing::TestCase("eco_string_flat keys a flat copy by the rope's word after the copy's allocation moved it",
                                test_flat_cache_rope_moved_by_copy));
}
