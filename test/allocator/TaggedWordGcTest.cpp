// For some custom types the compiler records the constructor of a value in the heap word that refers to it. Such a type
// is a *tagged union*, and the constructor's index is in bits 43 to 52 of the word, above the address
// (`WORD_TAG_MASK` in `Heap.hpp`). A collector that moves an object writes new words for it, and one that leaves those
// bits out turns one constructor into another without any sign of damage. Equality that ignores them takes two
// constructors over the same object for one, and hashing that ignores them gives both the same hash. These tests look
// for such faults.
//
// Below, a *tagged word* is one with a constructor index in it, and the index is its *tag*. The tests make most of
// them with `withTag`, from words that refer to Strings.
//
// The collection tests share `scenario`, which puts six tagged words in six places: a root, a field of a `Custom`, a
// field of a `Record`, the head of a list cell, an element of an array, and a JIT root, which is a root that is a bare
// 64-bit word. A minor collection tests a JIT root against the heap's address range. If it tested the whole word, a
// tagged one would seem to lie outside the heap and would not be updated. The six tags are 1, 5, 6, 7, 1023 (the
// largest that fits) and 9. Each of the six Strings also has an untagged root.
//
// What the tests establish:
//
// - The five tests that run `scenario`: each word still has its tag, and still leads to its String, after one minor
//   collection of the semi-space nursery with the serial copier, one with four minor threads configured, one minor
//   collection of the region nursery, four of them, and a minor, a major and a minor collection with that nursery.
// - `cafPromotion`: the word that `eco_caf_promote` returns has the tag of the word it was given, and a tagged word in
//   a field of the value still has its tag and its text.
// - `equalityAndHash`: `==` tells apart words that differ only in their tags, also in a field and for the empty
//   String, and `FNV.hash` gives two such words different hashes.
//
// Among what is not tested:
//
// - In all but the test of four minors, a tagged word that the collections did not rewrite at all. It keeps its tag,
//   and in a build without `ECO_HEAP_VALIDATE` it can still lead to the String, through the forward header left at the
//   old address.
// - Whether objects moved, were tenured or were promoted, and whether several threads took part in a collection.
// - A major collection of tenured objects. The one here runs after a single minor, with the objects still in the
//   nursery.
// - Tagged words in closures, tuples and other objects, and tagged words that refer to a `Custom` during a collection.

#include "TaggedWordGcTest.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "NurserySpace.hpp"
#include "StringOps.hpp"
#include "TestHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"

// Declared here because no header that this file includes declares them. `PermanentSpace.hpp` has the contract of the
// first. The second returns the value hash of any boxed value.
extern "C" std::uint64_t eco_caf_promote(std::uint64_t bits, std::uint64_t* slot);
extern "C" int64_t Eco_Kernel_FNV_hash(HPtr value);

using namespace Elm;

namespace {

/// The position in a word of the lowest bit of the tag. The bits below it are the address.
constexpr unsigned kTagShift = 43;

/// Returns the word `p` with the tag `idx`, which must be at most 1023. `p` must not have a tag yet, because the two
/// would be combined.
HPointer withTag(HPointer p, u32 idx) {
    return hpFromBits(hpBits(p) | (static_cast<u64>(idx) << kTagShift));
}

/// Returns the tag of the word `bits`, or 0 if it has none.
u32 tagOf(u64 bits) {
    return static_cast<u32>((bits >> kTagShift) & 0x3FF);
}

/// Returns a new String of the characters of `s`, which must be ASCII. A GC point unless `s` is empty.
HPointer str(const std::string& s) {
    return alloc::allocString(std::u16string(s.begin(), s.end()));
}

/// Returns whether `bits` is a heap word with the tag `idx` that leads to the same object as `same`, and that object is
/// a flat String (`Tag_String`) with the text `text`, which must be ASCII.
///
/// Both words are resolved with `Allocator::resolve`, which follows forward headers. A word that still holds an old
/// address therefore passes if forward headers still lead from there to where the object is now. A tenure job of the
/// region nursery leaves no forward header in an object it copies, so a word that still holds a nursery address does
/// not pass once `same` refers to the copy in the old generation. An `ECO_HEAP_VALIDATE` build aborts on a word that
/// refers to a part of the nursery not in use.
///
/// The first thing found wrong is printed to stderr after `where`.
bool namesString(Allocator& a, u64 bits, u32 idx, const std::string& text, HPointer same, const char* where) {
    if (tagOf(bits) != idx) {
        std::fprintf(stderr, "  %s: tag %u, expected %u (word 0x%016llx)\n", where, tagOf(bits), idx,
                     static_cast<unsigned long long>(bits));
        return false;
    }
    if (isConstantBits(bits)) {
        std::fprintf(stderr, "  %s: a constant word\n", where);
        return false;
    }
    void* obj = a.resolve(hpFromBits(bits));
    if (obj != a.resolve(same)) {
        std::fprintf(stderr, "  %s: names %p, but the object is now at %p\n", where, obj, a.resolve(same));
        return false;
    }
    if (getHeader(obj)->tag != Tag_String) {
        std::fprintf(stderr, "  %s: object tag %u, expected a String\n", where, getHeader(obj)->tag);
        return false;
    }
    const std::u16string got = StringOps::toStdU16String(obj);
    if (got != std::u16string(text.begin(), text.end())) {
        std::fprintf(stderr, "  %s: wrong text\n", where);
        return false;
    }
    return true;
}

/// Checks that tagged words in the six places the file comment lists survive `collect`, which is called once and should
/// run the collections under test.
///
/// Afterwards each word must pass `namesString` against the untagged root of its String. All six are checked, and the
/// roots removed, before the test fails because of any of them.
void scenario(Allocator& a, const std::function<void(Allocator&)>& collect) {
    RootSet& roots = a.getRootSet();

    // The untagged roots, which `namesString` compares the tagged words with.
    std::vector<std::string> texts = {"in a root slot", "in a Custom field", "in a record field",
                                      "in a list head", "in an array element", "in a JIT root"};
    std::vector<HPointer> plain(texts.size());
    for (size_t i = 0; i < texts.size(); ++i) {
        plain[i] = str(texts[i]);
        roots.addRoot(&plain[i]);
    }

    HPointer rootSlot = withTag(plain[0], 1);
    roots.addRoot(&rootSlot);

    HPointer custom = alloc::custom(0, {alloc::boxed(withTag(plain[1], 5)), alloc::boxed(str("plain"))},
                                    std::vector<u8>{0, 0});
    roots.addRoot(&custom);

    HPointer record = alloc::record({alloc::boxed(withTag(plain[2], 6))}, std::vector<u8>{0});
    roots.addRoot(&record);

    HPointer list = alloc::cons(alloc::boxed(withTag(plain[3], 7)), alloc::listNil(), u8{0});
    roots.addRoot(&list);

    HPointer array = alloc::allocArray(4);
    roots.addRoot(&array);
    TEST_ASSERT(alloc::arrayPushKind(a.resolve(array), alloc::boxed(withTag(plain[4], 1023)), 0));

    uint64_t jitSlot = hpBits(withTag(plain[5], 9));
    roots.addJitRoot(&jitSlot);

    collect(a);

    bool ok = true;
    ok &= namesString(a, hpBits(rootSlot), 1, texts[0], plain[0], "root slot");
    ok &= namesString(a, hpBits(static_cast<Custom*>(a.resolve(custom))->values[0].p), 5, texts[1], plain[1],
                      "Custom field");
    ok &= namesString(a, hpBits(static_cast<Record*>(a.resolve(record))->values[0].p), 6, texts[2], plain[2],
                      "record field");
    ok &= namesString(a, hpBits(static_cast<Cons*>(a.resolve(list))->head.p), 7, texts[3], plain[3], "list head");
    ok &= namesString(a, hpBits(static_cast<ElmArray*>(a.resolve(array))->elements[0].p), 1023, texts[4], plain[4],
                      "array element");
    ok &= namesString(a, jitSlot, 9, texts[5], plain[5], "JIT root");

    roots.removeJitRoot(&jitSlot);
    roots.removeRoot(&array);
    roots.removeRoot(&list);
    roots.removeRoot(&record);
    roots.removeRoot(&custom);
    roots.removeRoot(&rootSlot);
    for (auto& p : plain) roots.removeRoot(&p);
    TEST_ASSERT(ok);
}

/// Runs one minor collection.
void minorOnce(Allocator& a) { a.minorGC(); }

/// Runs four minor collections. In a region nursery with the default promotion age that is one more than
/// `promoteToOldGen` runs to move an object to the old generation.
void minorUntilTenured(Allocator& a) {
    for (int i = 0; i < 4; ++i) a.minorGC();
}

/// Runs a minor, a major and a minor collection. In the region nursery an object made just before is not yet tenured
/// when the major collection runs.
void minorThenMajor(Allocator& a) {
    a.minorGC();
    a.majorGC();
    a.minorGC();
}

/// Checks that `eco_caf_promote`, which copies the value of a CAF (a top-level constant) into permanent space, keeps
/// the tag of the word it is given and that of a word in a field of the value.
///
/// Whether anything was copied is not checked. The checks also hold if the function returns the word it was given, as
/// it does when promotion is turned off.
void cafPromotion() {
    Allocator& a = initAllocator();
    HPointer field = str("in a CAF field");
    HPointer custom = alloc::custom(0, {alloc::boxed(withTag(field, 3))}, std::vector<u8>{0});
    std::uint64_t slot = 0;
    const std::uint64_t in = hpBits(withTag(custom, 4));
    const std::uint64_t out = eco_caf_promote(in, &slot);
    bool ok = tagOf(out) == 4;
    if (!ok) std::fprintf(stderr, "  CAF root: tag %u, expected 4\n", tagOf(out));
    // A promoted value's field refers to a copy of the String, not to `field`. The address to compare with is therefore
    // taken from the word itself, and only the tag, the kind of object and the text are really checked.
    const u64 f = hpBits(static_cast<Custom*>(a.resolve(hpFromBits(out)))->values[0].p);
    ok &= namesString(a, f, 3, "in a CAF field", hpFromBits(f & ((1ULL << kTagShift) - 1)), "CAF field");
    TEST_ASSERT(ok);
}

/// Returns `p` in the form that the C functions of the kernels take.
HPtr toHPtr(HPointer p) { return HPtr::fromBits(hpBits(p)); }

/// Returns whether `a == b` in Elm, as the kernel for `==` decides it.
bool equal(HPointer a, HPointer b) {
    return Elm_Kernel_Utils_equal(toHPtr(a), toHPtr(b)).toBits() == hpBits(alloc::elmTrue());
}

/// Checks that `==` and `FNV.hash` take account of tags.
///
/// By `==`, two words for one String are equal if their tags are, and unequal if the tags differ or only one has a tag.
/// The same holds for the word of the empty String, which is an embedded constant. Two `Custom`s whose only field is a
/// tagged word for that first String are equal if the tags are, and unequal if they differ.
///
/// By `FNV.hash`, equal words have equal hashes, as do two equal `Custom`s, and two words with different tags have
/// different hashes. The equal words are identical, bit for bit. Hashes of a tagged empty String are not checked, nor
/// are those of unequal `Custom`s.
void equalityAndHash() {
    Allocator& a = initAllocator();
    HPointer s = str("payload");
    a.getRootSet().addRoot(&s);
    const HPointer a1 = withTag(s, 1), a1b = withTag(s, 1), b2 = withTag(s, 2);

    bool ok = true;
    ok &= equal(a1, a1b);
    ok &= !equal(a1, b2);
    ok &= !equal(a1, s);

    HPointer ca = alloc::custom(0, {alloc::boxed(a1)}, std::vector<u8>{0});
    a.getRootSet().addRoot(&ca);
    HPointer cb = alloc::custom(0, {alloc::boxed(withTag(s, 2))}, std::vector<u8>{0});
    a.getRootSet().addRoot(&cb);
    HPointer cc = alloc::custom(0, {alloc::boxed(withTag(s, 1))}, std::vector<u8>{0});
    a.getRootSet().addRoot(&cc);
    ok &= !equal(ca, cb);   // The fields refer to one String under different tags.
    ok &= equal(ca, cc);

    // 0x6 is the word of the empty String. With a tag it is the value `A ""`, if `A` is a constructor of a tagged union
    // whose one field the compiler keeps as the word itself.
    const HPointer emptyA = hpFromBits(0x6ULL | (1ULL << kTagShift));
    const HPointer emptyB = hpFromBits(0x6ULL | (2ULL << kTagShift));
    ok &= equal(emptyA, hpFromBits(0x6ULL | (1ULL << kTagShift)));
    ok &= !equal(emptyA, emptyB);
    ok &= !equal(emptyA, alloc::emptyString());

    ok &= Eco_Kernel_FNV_hash(toHPtr(a1)) == Eco_Kernel_FNV_hash(toHPtr(a1b));
    ok &= Eco_Kernel_FNV_hash(toHPtr(ca)) == Eco_Kernel_FNV_hash(toHPtr(cc));
    ok &= Eco_Kernel_FNV_hash(toHPtr(a1)) != Eco_Kernel_FNV_hash(toHPtr(b2));

    a.getRootSet().removeRoot(&cc);
    a.getRootSet().removeRoot(&cb);
    a.getRootSet().removeRoot(&ca);
    a.getRootSet().removeRoot(&s);
    TEST_ASSERT(ok);
}

}  // namespace

// The configurations of the first two tests decide which copier runs. One thread selects the serial copier. With four
// threads and no minimum size, even a heap as small as this one is given to the parallel copier.
void registerTaggedWordGcTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("TaggedWordGc: serial legacy minor keeps tags", [] {
        HeapConfig cfg;
        cfg.gc_minor_threads = 1;
        scenario(initLegacyAllocator(cfg), minorOnce);
    }));
    suite.add(Testing::UnitTest("TaggedWordGc: parallel legacy minor keeps tags", [] {
        HeapConfig cfg;
        cfg.gc_minor_threads = 4;
        cfg.minor_parallel_min_bytes = 0;
        scenario(initLegacyAllocator(cfg), minorOnce);
    }));
    suite.add(Testing::UnitTest("TaggedWordGc: region minor keeps tags", [] {
        scenario(initAllocator(), minorOnce);
    }));
    suite.add(Testing::UnitTest("TaggedWordGc: region minors through tenuring keep tags", [] {
        scenario(initAllocator(), minorUntilTenured);
    }));
    suite.add(Testing::UnitTest("TaggedWordGc: a major collection keeps tags", [] {
        scenario(initAllocator(), minorThenMajor);
    }));
    suite.add(Testing::UnitTest("TaggedWordGc: CAF promotion keeps tags", cafPromotion));
    suite.add(Testing::UnitTest("TaggedWordGc: == and FNV.hash compare tags", equalityAndHash));
}
