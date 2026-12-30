// Elm's `==` and `compare` on Strings must depend only on the text. The runtime stores a String that is not empty in
// one of six heap forms, and two Strings with the same text can have different forms, so a comparison that is wrong for
// one pair of forms would break `==`, `Dict` and `Set` for some values and not for others. This test runs
// `StringOps::equal` and `StringOps::compare` on every ordered pair from a set of Strings that covers the six forms.
//
// The six forms, by tag:
//
//   Tag_String             A flat leaf of UTF-16 units.
//   Tag_StringRope         A concatenation of two Strings, whose forms may differ.
//   Tag_StringSlice        A range of a `Tag_String` or a `Tag_LargeStringHeader`.
//   Tag_LargeStringHeader  A header object that refers to a separate, pinned body of UTF-16 units.
//   Tag_StringUtf8View     A range of ASCII bytes in a Bytes value or a UTF-8 leaf.
//   Tag_StringUtf8Leaf     A flat leaf of ASCII bytes.
//
// `alloc::allocString` makes a leaf or a large String according to the size in bytes, and the size at which a large
// one begins is the large-object threshold. So the fixture has two base texts, both ASCII:
//
//   - S, 300 units, in every form but the large header.
//   - L, 5000 units, which is over the threshold as UTF-16 and under it as UTF-8. It is in every form but the UTF-16
//     leaf. S is a prefix of L.
//
// Variants of S and L, each in one to three forms, differ from their base in one unit (the first, one in the middle,
// or the last) or lack the last unit. The unit put in is printable ASCII, a control character, a Latin letter outside
// ASCII, a Chinese character or a lone surrogate.
//
// The one test establishes, for the Strings as built and again after a minor and a major collection:
//
//   - `equal` is true exactly when the two texts are the same, and the sign of `compare` is that of `std::u16string`'s
//     comparison, which orders by UTF-16 unit.
//   - `compare` changes sign when its arguments are swapped, and is 0 exactly when `equal` is true.
//   - After all the pairs, each String is at the same address, with the same tag, length and, for a rope, the same two
//     child words. In builds with `ENABLE_GC_STATS`, the allocator's count of objects allocated has not changed
//     either. Neither function may flatten a String or allocate.
//
// Among what is not tested: the empty String, a UTF-8 view of a UTF-8 leaf, a rope with a large String as a child, and
// whether the collections between the two passes moved anything.

#include "StringFormsCompareTest.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "TestHelpers.hpp"
#include <string>
#include <vector>
#include <cstring>
#include <iostream>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// A fixed block of heap words that the collector treats as roots, so that a value put in it survives a collection and
/// its word is kept current.
///
/// The slots are rooted from construction to destruction, on the calling thread's range stack. The destructor pops both
/// of the thread's shadow stacks back to where they were, so pools must be destroyed in the reverse of the order they
/// were made in. A pool cannot be copied, because the collector holds the address of its slots. A slot not in use holds
/// the empty String.
struct RootedPool {
    /// The number of slots.
    static constexpr unsigned kMax = 64;
    HPointer slot[kMax];
    unsigned used = 0;
    EcoRootMark mark;  ///< Where the shadow stacks stood before the pool was rooted.
    /// Fills the slots with the empty String and roots them. The thread must have a heap.
    RootedPool() {
        for (auto& s : slot) s = alloc::emptyString();
        mark = ecoRootMark();
        ecoRootRangePush(slot, kMax, ~0ULL);
    }
    ~RootedPool() { ecoRootRelease(mark); }
    RootedPool(const RootedPool&) = delete;
    RootedPool& operator=(const RootedPool&) = delete;
    /// Stores `h` in the next free slot and returns the slot's index. Fails the test if the pool is full.
    unsigned put(HPointer h) {
        if (used >= kMax) TEST_FAIL("RootedPool full");
        slot[used] = h;
        return used++;
    }
    /// Empties the pool, so that it no longer keeps alive what was in it. Earlier indices are free for reuse.
    void reset() {
        for (unsigned i = 0; i < used; ++i) slot[i] = alloc::emptyString();
        used = 0;
    }
};

/// Returns the address of the object `hp` refers to, or null if `hp` is an embedded constant, such as the empty String.
/// The address is good until the next collection.
void* rz(HPointer hp) {
    if (alloc::isConstant(hp)) return nullptr;
    return Allocator::instance().resolve(hp);
}

/// Returns the units of `s` as bytes. Fails the test if one of them is not ASCII.
std::string ascii(const std::u16string& s) {
    std::string r;
    r.reserve(s.size());
    for (char16_t c : s) {
        if (c >= 0x80) TEST_FAIL("ascii(): non-ASCII content given to a UTF-8 builder");
        r.push_back(static_cast<char>(c));
    }
    return r;
}

/// Returns the name of the tag `t`, for messages, or "other" if it is not one that this test expects to meet. The text
/// is a string literal.
const char* tagName(u32 t) {
    switch (t) {
        case Tag_String: return "Tag_String";
        case Tag_StringRope: return "Tag_StringRope";
        case Tag_StringSlice: return "Tag_StringSlice";
        case Tag_LargeStringHeader: return "Tag_LargeStringHeader";
        case Tag_StringUtf8View: return "Tag_StringUtf8View";
        case Tag_StringUtf8Leaf: return "Tag_StringUtf8Leaf";
        case Tag_ByteBuffer: return "Tag_ByteBuffer";
        case Tag_LargeByteHeader: return "Tag_LargeByteHeader";
        default: return "other";
    }
}

/// Returns -1, 0 or 1, the sign of `v`.
int sgn(int v) { return (v > 0) - (v < 0); }

/// Returns the sign that `StringOps::compare` must have for the texts `a` and `b`: that of their order by UTF-16 unit.
int oracleCompare(const std::u16string& a, const std::u16string& b) {
    return sgn(a.compare(b));
}

/// One String under test, with the text it was built to hold.
struct Entry {
    unsigned slot;          ///< Its index in the entries pool.
    std::u16string content;
    std::string name;
};

/// Builds Strings of a chosen form and adds them to the set under test.
///
/// `u16`, `utf8Leaf`, `utf8View`, `slice` and `rope` each add one entry, and fail the test if the result does not have
/// the expected tag. So a runtime that starts to choose another form fails here, rather than leaving a form untested.
/// The pieces that `rope` joins are not checked in this way.
///
/// The builder keeps references to two pools and a vector, which must outlive it.
struct Builder {
    RootedPool& entries;      ///< Holds the finished Strings.
    RootedPool& scratch;      ///< Holds bases and pieces. The caller may reset it between builds.
    std::vector<Entry>& out;  ///< Gets a record of each finished String.

    /// Fails the test, naming `name`, unless `h` is an object with the tag `tag`.
    void expectTag(HPointer h, u32 tag, const std::string& name) {
        void* o = rz(h);
        if (!o) TEST_FAIL("precondition: " + name + " built the empty constant");
        u32 got = alloc::getTag(o);
        if (got != tag)
            TEST_FAIL("precondition: " + name + " built " + tagName(got) + ", expected " +
                      tagName(tag));
    }

    /// Adds the String `h`, which must hold `c`, as an entry called `name`. Fails the test unless its tag is `tag`.
    void add(HPointer h, const std::u16string& c, u32 tag, const std::string& name) {
        expectTag(h, tag, name);
        out.push_back(Entry{entries.put(h), c, name});
    }

    /// Adds what `alloc::allocString` makes of `c`: a `Tag_String`, or a `Tag_LargeStringHeader` from the large-object
    /// threshold up. `tag` says which of them is expected.
    void u16(const std::u16string& c, u32 tag, const std::string& name) {
        add(alloc::allocString(c), c, tag, name);
    }

    /// Adds a UTF-8 leaf of `c`, which must be ASCII.
    void utf8Leaf(const std::u16string& c, const std::string& name) {
        std::string b = ascii(c);
        add(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(b.data()),
                                             static_cast<u32>(b.size())),
            c, Tag_StringUtf8Leaf, name);
    }

    /// Adds a UTF-8 view of `c`, which must be ASCII, in a new Bytes value with `pad` other bytes before it and
    /// `tail` after it. `bufTag` is the tag expected of the Bytes value: `Tag_ByteBuffer`, or
    /// `Tag_LargeByteHeader` if its size reaches the large-object threshold.
    void utf8View(const std::u16string& c, size_t pad, size_t tail, u32 bufTag,
                  const std::string& name) {
        std::string b = std::string(pad, '#') + ascii(c) + std::string(tail, '~');
        HPointer bb = alloc::allocByteBuffer(reinterpret_cast<const u8*>(b.data()), b.size());
        expectTag(bb, bufTag, name + " (backing buffer)");
        unsigned s = scratch.put(bb);
        add(StringOps::makeUtf8View(scratch.slot[s], static_cast<u32>(pad),
                                    static_cast<u32>(c.size())),
            c, Tag_StringUtf8View, name);
    }

    /// Adds a slice that is `c` within a new UTF-16 String with `pad` other units before it and `tail` after it.
    /// `baseTag` is the tag expected of that String: `Tag_String` or `Tag_LargeStringHeader`, by its size.
    void slice(const std::u16string& c, size_t pad, size_t tail, u32 baseTag,
               const std::string& name) {
        std::u16string b = std::u16string(pad, u'#') + c + std::u16string(tail, u'~');
        HPointer base = alloc::allocString(b);
        expectTag(base, baseTag, name + " (base)");
        unsigned s = scratch.put(base);
        add(StringOps::makeSlice(scratch.slot[s], static_cast<u32>(pad),
                                 static_cast<u32>(c.size())),
            c, Tag_StringSlice, name);
    }

    /// The way to build one piece of a rope. `P_U16` uses `alloc::allocString`, so a long enough piece would be a large
    /// String and not a leaf.
    enum Piece { P_U16, P_UTF8LEAF, P_UTF8VIEW, P_SLICE };

    /// Builds a String of `c` in the way `k` says and returns its index in `scratch`. `c` must not be empty, and must
    /// be ASCII for the two UTF-8 kinds.
    unsigned piece(const std::u16string& c, Piece k) {
        HPointer h{};
        switch (k) {
            case P_U16: h = alloc::allocString(c); break;
            case P_UTF8LEAF: {
                std::string b = ascii(c);
                h = StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(b.data()),
                                                     static_cast<u32>(b.size()));
                break;
            }
            case P_UTF8VIEW: {
                std::string b = "##" + ascii(c);
                unsigned s = scratch.put(
                    alloc::allocByteBuffer(reinterpret_cast<const u8*>(b.data()), b.size()));
                h = StringOps::makeUtf8View(scratch.slot[s], 2, static_cast<u32>(c.size()));
                break;
            }
            case P_SLICE: {
                std::u16string b = u"##" + c + u"~";
                unsigned s = scratch.put(alloc::allocString(b));
                h = StringOps::makeSlice(scratch.slot[s], 2, static_cast<u32>(c.size()));
                break;
            }
        }
        return scratch.put(h);
    }

    /// Adds a rope of `c`, cut into pieces at the indices `cuts`, with the piece at `i` built as `kinds[i]` says.
    ///
    /// `cuts` must be ascending and lie strictly inside `c`, and must not be empty. `kinds` must have one element more
    /// than `cuts`, or the test fails. The pieces are joined as p0 + (p1 + (p2 ...)) if `rightLeaning`, and otherwise
    /// as ((p0 + p1) + p2) and so on.
    void rope(const std::u16string& c, const std::vector<size_t>& cuts,
              const std::vector<Piece>& kinds, bool rightLeaning, const std::string& name) {
        std::vector<size_t> b = {0};
        b.insert(b.end(), cuts.begin(), cuts.end());
        b.push_back(c.size());
        if (kinds.size() + 1 != b.size()) TEST_FAIL("rope(): kinds/cuts mismatch");
        std::vector<unsigned> ps;
        for (size_t i = 0; i + 1 < b.size(); ++i)
            ps.push_back(piece(c.substr(b[i], b[i + 1] - b[i]), kinds[i]));
        unsigned acc;
        if (rightLeaning) {
            acc = ps.back();
            for (size_t i = ps.size() - 1; i-- > 0;)
                acc = scratch.put(StringOps::makeRope(scratch.slot[ps[i]], scratch.slot[acc]));
        } else {
            acc = ps.front();
            for (size_t i = 1; i < ps.size(); ++i)
                acc = scratch.put(StringOps::makeRope(scratch.slot[acc], scratch.slot[ps[i]]));
        }
        add(scratch.slot[acc], c, Tag_StringRope, name);
    }
};

/// Returns `n` units of ASCII letters, digits, spaces and punctuation, the same on every call. A shorter text is a
/// prefix of a longer one. No two neighbouring units are the same. The text never contains `#`, `~` or
/// a backquote, which this test uses for padding and for changes.
std::u16string makeText(size_t n) {
    static const char kAlpha[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 .,;:!?-_()[]";
    const size_t m = sizeof(kAlpha) - 1;
    std::u16string s;
    s.reserve(n);
    for (size_t i = 0; i < n; ++i) s.push_back(static_cast<char16_t>(kAlpha[(i * 7 + i / 13) % m]));
    return s;
}

/// Returns `s` with the unit at `at`, which must be less than its length, replaced by `u`.
std::u16string withUnit(std::u16string s, size_t at, char16_t u) {
    s[at] = u;
    return s;
}

/// What is recorded of a String object before and after the comparisons, to check that they did not change it. Its
/// units, and the base and offset of a slice or view, are not recorded. All zero for an embedded constant.
struct Snapshot {
    void* addr;
    u32 tag;
    u32 size;
    uint64_t left, right;  ///< The words of a rope's children, or 0 for any other form.
};

/// Records the present state of the String `h`. Its units are not read.
Snapshot snap(HPointer h) {
    Snapshot s{};
    s.addr = rz(h);
    if (!s.addr) return s;
    s.tag = alloc::getTag(s.addr);
    s.size = static_cast<Header*>(s.addr)->size;
    if (s.tag == Tag_StringRope) {
        auto* r = static_cast<ElmStringRope*>(s.addr);
        std::memcpy(&s.left, &r->left, sizeof(u64));
        std::memcpy(&s.right, &r->right, sizeof(u64));
    }
    return s;
}

/// Checks `equal` and `compare` on every ordered pair of `es`, each entry with itself included, as the file comment
/// sets out, and returns the number of pairs.
///
/// `entries` is the pool that the entries' slots refer to. A failed check does not stop the run. At the end the test
/// fails if there were any, with a message that names `phase`, gives their number and lists the first 20.
size_t runMatrix(RootedPool& entries, const std::vector<Entry>& es, const char* phase) {
    std::vector<Snapshot> before;
    for (const auto& e : es) before.push_back(snap(entries.slot[e.slot]));

#if ENABLE_GC_STATS
    const uint64_t allocs0 = Allocator::instance().getCombinedStats().objects_allocated;
#endif
    size_t pairs = 0;
    std::string failures;
    unsigned nfail = 0;
    auto fail = [&](const std::string& m) {
        if (nfail++ < 20) failures += "    " + m + "\n";
    };

    for (size_t i = 0; i < es.size(); ++i) {
        for (size_t j = 0; j < es.size(); ++j) {
            void* a = rz(entries.slot[es[i].slot]);
            void* b = rz(entries.slot[es[j].slot]);
            const bool same = es[i].content == es[j].content;
            const int want = oracleCompare(es[i].content, es[j].content);
            const bool eq = StringOps::equal(a, b);
            const int c = sgn(StringOps::compare(a, b));
            const int cr = sgn(StringOps::compare(b, a));
            const std::string pair = es[i].name + " vs " + es[j].name;
            if (eq != same)
                fail(pair + ": equal = " + (eq ? "true" : "false") + ", content " +
                     (same ? "equal" : "differs"));
            if (c != want)
                fail(pair + ": compare sign " + std::to_string(c) + ", oracle " +
                     std::to_string(want));
            if (c != -cr)
                fail(pair + ": not antisymmetric (" + std::to_string(c) + " vs reverse " +
                     std::to_string(cr) + ")");
            if (eq != (c == 0))
                fail(pair + ": equal and compare disagree");
            ++pairs;
        }
    }

#if ENABLE_GC_STATS
    const uint64_t allocs1 = Allocator::instance().getCombinedStats().objects_allocated;
    if (allocs1 != allocs0)
        fail("equal/compare allocated " + std::to_string(allocs1 - allocs0) +
             " objects (they must never flatten or allocate)");
#endif
    for (size_t i = 0; i < es.size(); ++i) {
        Snapshot now = snap(entries.slot[es[i].slot]);
        const Snapshot& was = before[i];
        if (now.addr != was.addr || now.tag != was.tag || now.size != was.size ||
            now.left != was.left || now.right != was.right)
            fail(es[i].name + ": object changed across equal/compare (was " + tagName(was.tag) +
                 ", now " + tagName(now.tag) + ")");
    }

    if (nfail) {
        TEST_FAIL(std::string("HEAP_025 matrix (") + phase + "): " + std::to_string(nfail) +
                  " failure(s), first ones:\n" + failures);
    }
    return pairs;
}

/// Builds the fixture, checks that it contains all six forms, and runs `runMatrix` before and after a collection.
///
/// It fails, rather than being skipped, if the default configuration turns UTF-8 Strings off, or has a large-object
/// threshold that does not fall between the sizes of L in the two encodings. It prints the number of Strings, and the
/// number of pairs compared in the two runs together.
void test_six_forms_equal_and_compare() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    if (!Allocator::instance().getConfig().utf8_strings_enabled)
        TEST_FAIL("precondition: utf8_strings_enabled is off, the UTF-8 forms cannot be built");

    RootedPool entries;
    RootedPool scratch;
    std::vector<Entry> es;
    Builder B{entries, scratch, es};

    const std::u16string L = makeText(5000);
    const std::u16string S = L.substr(0, 300);
    const size_t lot = Allocator::instance().getLargeObjectThreshold();
    if (!(sizeof(ElmString) + 2 * L.size() >= lot && sizeof(ElmStringUtf8Leaf) + L.size() + 8 < lot))
        TEST_FAIL("precondition: large_object_threshold " + std::to_string(lot) +
                  " does not split the 5000-unit text between UTF-16 (large) and UTF-8 (small)");

    // ---- SMALL text S, every form but the large header ----
    B.u16(S, Tag_String, "S:u16leaf");
    B.utf8Leaf(S, "S:utf8leaf");
    B.utf8View(S, 3, 5, Tag_ByteBuffer, "S:utf8view");
    B.slice(S, 4, 9, Tag_String, "S:slice");
    B.rope(S, {150}, {Builder::P_U16, Builder::P_U16}, false, "S:rope(u16+u16)");
    B.rope(S, {7, 150, 151, 299},
           {Builder::P_UTF8LEAF, Builder::P_SLICE, Builder::P_U16, Builder::P_UTF8VIEW,
            Builder::P_U16},
           true, "S:rope(mixed,5 pieces)");
    B.rope(S, {100, 200},
           {Builder::P_UTF8VIEW, Builder::P_UTF8LEAF, Builder::P_SLICE}, false,
           "S:rope(utf8view+utf8leaf+slice)");

    // ---- LARGE text L: every form but the UTF-16 leaf ----
    B.u16(L, Tag_LargeStringHeader, "L:largeheader");
    B.utf8Leaf(L, "L:utf8leaf");
    B.utf8View(L, 10, 20, Tag_ByteBuffer, "L:utf8view(bytebuffer)");
    B.utf8View(L, 100, 4000, Tag_LargeByteHeader, "L:utf8view(largebytes)");
    B.slice(L, 50, 60, Tag_LargeStringHeader, "L:slice(of largeheader)");
    B.rope(L, {2500}, {Builder::P_U16, Builder::P_U16}, false, "L:rope(u16+u16)");
    B.rope(L, {1, 2500, 4999},
           {Builder::P_U16, Builder::P_UTF8LEAF, Builder::P_SLICE, Builder::P_UTF8VIEW}, true,
           "L:rope(mixed,4 pieces)");
    scratch.reset();

    // ---- differing content ----
    const std::u16string sLast = withUnit(S, 299, u'~');            // Orders after S, by the last unit.
    const std::u16string sFirst = withUnit(S, 0, u' ');             // Orders before S, by the first unit.
    const std::u16string sShort = S.substr(0, 299);                 // S without its last unit.
    const std::u16string lMid = withUnit(L, 2500, u'`');            // At a cut of the ropes.
    const std::u16string lLast = withUnit(L, 4999, u'~');
    const std::u16string sHigh = withUnit(S, 150, u'é');       // Orders after S.
    const std::u16string sCjk = withUnit(S, 150, u'中');        // Orders after sHigh.
    const std::u16string sLow = withUnit(S, 150, u'\u0001');        // Orders before S.

    B.u16(sLast, Tag_String, "sLast:u16leaf");
    B.utf8Leaf(sLast, "sLast:utf8leaf");
    B.rope(sLast, {298}, {Builder::P_UTF8VIEW, Builder::P_U16}, false, "sLast:rope");
    B.utf8View(sFirst, 1, 1, Tag_ByteBuffer, "sFirst:utf8view");
    B.slice(sFirst, 1, 1, Tag_String, "sFirst:slice");
    B.utf8Leaf(sShort, "sShort:utf8leaf");
    B.rope(sShort, {150}, {Builder::P_SLICE, Builder::P_UTF8LEAF}, true, "sShort:rope");
    B.u16(lMid, Tag_LargeStringHeader, "lMid:largeheader");
    B.rope(lMid, {2500}, {Builder::P_UTF8LEAF, Builder::P_U16}, false, "lMid:rope");
    B.utf8Leaf(lLast, "lLast:utf8leaf");
    B.slice(lLast, 7, 0, Tag_LargeStringHeader, "lLast:slice(of largeheader)");
    B.u16(sHigh, Tag_String, "sHigh:u16leaf");
    B.rope(sHigh, {150, 151}, {Builder::P_UTF8LEAF, Builder::P_U16, Builder::P_UTF8VIEW}, false,
           "sHigh:rope(utf8+u16+utf8)");
    B.slice(sCjk, 2, 2, Tag_String, "sCjk:slice");
    B.rope(sLow, {150}, {Builder::P_UTF8LEAF, Builder::P_U16}, true, "sLow:rope");
    // A lone surrogate, which is above every other unit used here. It is far into a long text, because runs of
    // different widths are compared in blocks, and the difference should come after many equal ones.
    const std::u16string lSurr = withUnit(L, 4000, static_cast<char16_t>(0xD83D));
    B.u16(lSurr, Tag_LargeStringHeader, "lSurr:largeheader");
    B.rope(lSurr, {3990, 4010},
           {Builder::P_UTF8LEAF, Builder::P_U16, Builder::P_UTF8VIEW}, false, "lSurr:rope");
    scratch.reset();

    bool seen[6] = {};
    const u32 six[6] = {Tag_String, Tag_StringRope, Tag_StringSlice, Tag_LargeStringHeader,
                        Tag_StringUtf8View, Tag_StringUtf8Leaf};
    for (const auto& e : es) {
        u32 t = alloc::getTag(rz(entries.slot[e.slot]));
        for (int k = 0; k < 6; ++k) if (t == six[k]) seen[k] = true;
    }
    for (int k = 0; k < 6; ++k)
        if (!seen[k]) TEST_FAIL(std::string("precondition: no entry has ") + tagName(six[k]));

    size_t pairs = runMatrix(entries, es, "as built");

    // This is to compare Strings that a collection has moved. Nothing checks that any did move.
    Allocator::instance().minorGC();
    Allocator::instance().majorGC();
    pairs += runMatrix(entries, es, "after minor+major GC");
    std::cout << "    HEAP_025: " << es.size() << " strings, " << pairs << " ordered pairs\n";
}

} // namespace

void registerStringFormsCompareTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase(
        "HEAP_025 equal/compare agree across all six string forms and never flatten",
        test_six_forms_equal_and_compare));
}
