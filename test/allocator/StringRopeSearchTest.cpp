/**
 * The rope search of plans/string-rope-search-in-place.md (W2-W4): `forEachSegmentFrom`,
 * `forEachUnitMatchSegmented`, `unitsEqualAt`, and `contains`, `startsWith`, `endsWith`, `indexes`
 * and `split` on ropes.
 *
 * Haystacks are random rope trees (left spines, right spines and balanced trees, up to 96 leaves, so
 * deeper than the saturated height 63) over leaves of every non-rope form: UTF-16 leaves, slices,
 * UTF-8 leaves and UTF-8 views, now and then a large String, with leaves of one unit and others
 * shorter than the needle. The text uses a small alphabet (so matches are many and straddle
 * leaves), `é`, and surrogate pairs that a leaf boundary may split. Needles are drawn from the
 * text (lengths 1 to 8, and 200), plus the self-overlapping `aa` and `aba`, and are flat UTF-16,
 * UTF-8, or ropes themselves.
 *
 * The oracle is a naive search of the text as a `std::u16string`, overlapping and not, and with an
 * early stop after k matches. A fixed seed runs at least 100,000 (haystack, needle) cases; a
 * failure names the seed and the case.
 */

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

extern "C" Elm::HPtr eco_string_flat(Elm::HPtr s);
extern "C" uint64_t eco_string_flat_cached(uint64_t rope);

namespace {

constexpr uint64_t kSeed = 0x5eed2026113000ULL;

// HPointer slots rooted as one range record, so builders can keep intermediates across allocations.
struct RootedPool {
    static constexpr unsigned kMax = 1024;
    HPointer slot[kMax];
    unsigned used = 0;
    EcoRootMark mark;
    RootedPool() {
        for (auto& s : slot) s = alloc::emptyString();
        mark = ecoRootMark();
        ecoRootRangePush(slot, kMax, ~0ULL);
    }
    ~RootedPool() { ecoRootRelease(mark); }
    RootedPool(const RootedPool&) = delete;
    RootedPool& operator=(const RootedPool&) = delete;
    unsigned put(HPointer h) {
        if (used >= kMax) TEST_FAIL("RootedPool full");
        slot[used] = h;
        return used++;
    }
    void reset() {
        for (unsigned i = 0; i < used; ++i) slot[i] = alloc::emptyString();
        used = 0;
    }
};

void* rz(HPointer hp) {
    if (alloc::isConstant(hp)) return nullptr;
    return Allocator::instance().resolve(hp);
}

bool isAscii(const std::u16string& s) {
    for (char16_t c : s)
        if (c >= 0x80) return false;
    return true;
}

std::string bytesOf(const std::u16string& s) {
    std::string b;
    for (char16_t c : s) b.push_back(static_cast<char>(c));
    return b;
}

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

struct Gen {
    std::mt19937_64 rng;
    explicit Gen(uint64_t seed) : rng(seed) {}
    size_t below(size_t n) { return static_cast<size_t>(rng() % n); }
    bool chance(unsigned pct) { return below(100) < pct; }

    // A piece of text: ASCII from a small alphabet, or (when `wide`) with `é` and surrogate pairs.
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

// Builds a leaf holding `c` in a form chosen at random among those that can hold it.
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

// A random rope over `leaves` (pool slots, in order), as a left spine, a right spine or a balanced
// tree; returns its slot.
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

struct Hay {
    unsigned slot;
    std::u16string text;
};

// A random rope haystack of 2 to 96 leaves.
Hay buildHay(Gen& g, RootedPool& pool) {
    const size_t nLeaves = 2 + g.below(95);
    const bool large = g.chance(2);
    std::u16string text;
    std::vector<unsigned> leaves;
    for (size_t i = 0; i < nLeaves; ++i) {
        size_t len;
        if (large && i == nLeaves / 2) len = 4200;  // a large String (or a slice of one)
        else if (g.chance(25)) len = 1;
        else if (g.chance(25)) len = 2 + g.below(6);
        else len = 8 + g.below(120);
        std::u16string c = g.piece(len, g.chance(30));
        text += c;
        leaves.push_back(pool.put(buildLeaf(g, pool, c)));
    }
    return Hay{buildTree(g, pool, leaves), text};
}

// A needle drawn from `text` (or a fixed self-overlapping one), in a random form.
std::u16string needleText(Gen& g, const std::u16string& text) {
    if (g.chance(10)) return g.chance(50) ? u"aa" : u"aba";
    size_t len = g.chance(5) ? 200 : 1 + g.below(8);
    if (len > text.size()) len = text.size();
    size_t off = g.below(text.size() - len + 1);
    std::u16string n = text.substr(off, len);
    if (g.chance(15)) n.back() = (n.back() == u'a') ? u'b' : u'a';  // often absent
    return n;
}

HPointer buildNeedle(Gen& g, RootedPool& pool, const std::u16string& n) {
    if (n.size() >= 2 && g.chance(15)) {
        size_t cut = 1 + g.below(n.size() - 1);
        unsigned a = pool.put(buildLeaf(g, pool, n.substr(0, cut)));
        unsigned b = pool.put(buildLeaf(g, pool, n.substr(cut)));
        return StringOps::makeRope(pool.slot[a], pool.slot[b]);
    }
    return buildLeaf(g, pool, n);
}

std::string show(const std::vector<size_t>& v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size() && i < 12; ++i) s += (i ? "," : "") + std::to_string(v[i]);
    if (v.size() > 12) s += ",...(" + std::to_string(v.size()) + ")";
    return s + "]";
}

// ---------------------------------------------------------------------------------------------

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
        // Early stop: a callback returning false ends the walk after its segment.
        int calls = 0;
        bool all = StringOps::forEachSegmentFrom(
            rz(pool.slot[hay.slot]), 0, n, [&](const u16*, size_t) { return ++calls < 1; },
            [&](const u8*, size_t) { return ++calls < 1; });
        if (all || calls != 1) TEST_FAIL("forEachSegmentFrom: early stop did not stop after the first segment");
    }
}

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

// forEachUnitMatch over one run, against the oracle: haystacks of 0 to 300 units (so matches fall at
// every position of a 16-unit block, across block edges and in the scalar tail), of both widths,
// needles of both widths and of 1 to 40 units, with a needle unit at or above 0x80 against a byte
// haystack too.
// The differential of `test_run_search_differential`: `total` cases from `seed` on texts of up to
// `maxText - 1` units.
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

void test_run_search_differential() { G1SyntheticHeapScope g1Synthetic;
    runSearchDifferential(kSeed + 3, 301, 200000);
}

#ifdef ECO_UNIT_SEARCH_DISPATCH
// The differential under each search kernel tier this CPU supports (plans/native-vs-js-gaps.md N4), on texts
// of up to 1,200 units, so that matches fall at block edges, across blocks and in the scalar tail.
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

std::vector<i64> intList(HPointer list) {
    std::vector<i64> out;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        Unboxable u = c.current();
        if (c.currentKind() == 1) out.push_back(u.i);
        else out.push_back(static_cast<ElmInt*>(Allocator::instance().resolve(u.p))->value);
    }
    return out;
}

std::vector<std::u16string> stringList(HPointer list) {
    std::vector<std::u16string> out;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        HPointer p = c.current().p;
        out.push_back(alloc::isConstant(p) ? std::u16string() : StringOps::toStdU16String(rz(p)));
    }
    return out;
}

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

            // Affixes: a prefix and a suffix of the text, and each spoiled at one end.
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

            // slice, which split uses and which seeks into a rope with forEachSegmentFrom: a short
            // range (copied) and any range.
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

// eco_string_flat's cache (plans/native-vs-js-gaps.md N3): flattening ropes in turn returns the same flat
// copy for each rope while at most four are in use, across minor and major collections, and a fifth rope
// evicts the least recently used one, whose next flattening is a new copy. Each copy equals its rope. With
// the one-entry cache this replaced, every repeat in the alternation was a new copy.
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
        // An ASCII rope (flattened to UTF-8) and UTF-16 ones (a non-ASCII unit on the right).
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
    // Ropes 3 and 4 fill the cache past four entries: rope 0, the least recently used, goes.
    flats[3] = flat(3);
    TEST_ASSERT(same(flat(1), flats[1]));
    TEST_ASSERT(same(flat(2), flats[2]));
    flats[4] = flat(4);
    TEST_ASSERT(same(flat(3), flats[3]));
    HPointer again = flat(0);
    TEST_ASSERT(!same(again, flats[0]));
    TEST_ASSERT(StringOps::equal(Allocator::resolveFast(again), Allocator::resolveFast(ropes[0])));
    rs.restoreStackRangePoint(saved);
}

// plans/native-vs-js-gaps-2.md M1: `indexes` and `split` on a rope of at least 4,096 units search it in place
// the first time and through its flat copy (eco_string_flat's cache) when it is searched again, and `contains`
// uses a copy the cache holds; every result matches a naive search of the text, across collections. Ropes of
// ASCII leaves (a UTF-8 copy) and with `é` and surrogate pairs (a UTF-16 copy), in every leaf form.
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
            // From the second search on, the cache holds the rope's copy.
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

// startsWith and endsWith on a long rope tested again go through its flat copy (plans/native-perf-gaps-from-jvm-study.md
// P8.1 C2). The answers match the text with the cache empty (a rope's first test), filled (from its second
// consecutive test on), after a minor GC, after four other ropes' copies evicted its copy, and in a heap reset
// each round, so that no copy of the previous heap's rope at the same address answers.
void test_affix_long_ropes_flat_on_repeat() { G1SyntheticHeapScope g1Synthetic;
    Gen g(kSeed + 7);
    for (int round = 0; round < 24; ++round) {
        auto& alloc = initAllocator();
        RootedPool pool;
        const bool wide = round % 3 == 2;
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
            // Every fourth case tests a unit the text does not hold ('#'), at the far end of the affix.
            if (k % 4 == 3) {
                pre[n - 1] = u'#';
                suf[0] = u'#';
            }
            const unsigned ps = pool.put(buildNeedle(g, pool, pre));
            const unsigned ss = pool.put(buildNeedle(g, pool, suf));
            const bool wantPre = k % 4 != 3, wantSuf = k % 4 != 3;
            if (StringOps::startsWith(rz(pool.slot[ps]), rz(pool.slot[hay])) != wantPre) TEST_FAIL(where("startsWith", k));
            if (StringOps::endsWith(rz(pool.slot[ss]), rz(pool.slot[hay])) != wantSuf) TEST_FAIL(where("endsWith", k));
            // Two consecutive tests of the rope in each case: the second one made or found its copy.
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

// eco_string_flat keys a rope's flat copy by the rope's word after the copy is made. The copy's allocation
// may collect and move a young rope; keyed by the word it was called with, the entry would never be hit
// again, and the cache's root scanner would evacuate a word that no longer names the rope at the next
// collection. `requestMinor` makes the copy's allocation collect on every run, for a UTF-8 and a UTF-16 copy.
void test_flat_cache_rope_moved_by_copy() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    NurserySpace* nursery = AllocatorTestAccess::getNursery(alloc);
    TEST_ASSERT(nursery != nullptr);
    for (int wide = 0; wide < 2; ++wide) {
        HPointer slots[2];   // the rope, its flat copy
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

        // The rope's word now finds the copy, before and after another collection.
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
