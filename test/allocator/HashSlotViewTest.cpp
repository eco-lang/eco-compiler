// A `Hash.Hashed` is an Elm value paired with its hash, and one form of it is told from the plain value by a single bit
// of the word that refers to the object. A collector that drops the bit turns the `Hashed` into the plain value, and
// one that miscounts the object's size corrupts the heap. Neither need show until much later. These tests look for
// both faults, and for disagreement between the parts of the runtime that hash, compare and unpack a `Hashed`.
//
// The terms, which `Heap.hpp` and `ValueHash.hpp` define in full:
//
// - A *hash slot* is a place at the end of a `Custom` or `Record`, or in a String, that holds the object's hash or, in
//   a String, a number the hash follows from. 0 means "not computed". Here a *slotted* object is one with a slot, a
//   *plain* one has none, and a slot is *eager* if it is filled when the object is built and *empty* if it is left 0.
// - A *view* is a `Hashed` in the form of the object's own word with `VIEW_BIT` set. The word may also hold a
//   constructor index, in bits 43 to 52.
// - A *wrapper* is a `Hashed` in the form of an object of its own, an `ElmHashed`.
//
// Most tests use `smallCustom`, a `Custom` of one String and one Int, and `slottedCopy`, which copies a plain `Custom`
// into a slotted one. The collection tests share `scenario`, which holds views in a root, in two fields and in a JIT
// root, runs the collections it is given, and checks the views.
//
// What the tests establish:
//
// - `layout`: which bit the view bit is, that `hpToAddr` leaves it and the constructor index out, and that `retarget`
//   keeps both.
// - `sizes`: for eight field counts from 1 to 100, a slotted `Custom` is 8 bytes larger than the plain one, its slot is
//   its last word, and the two are equal and have the same hash.
// - The five tests that run `scenario`: each view still has its view bit, constructor index, slot and fields after one
//   serial and one parallel minor collection of the semi-space nursery, after one and after four minor collections of
//   the region nursery, and after minor and major collections in turn.
// - `cafPromotion`: the word that `eco_caf_promote` returns for a view, and a view in a field of the object it returns,
//   still have the view bit, and the hash slot of the object each refers to still has its hash.
// - `walker`: a view and a wrapper of one value have the same hash, alone and in a tuple, and the number in a view's
//   slot is taken as its hash. A slotted object that is not viewed hashes as the plain one does.
// - `lazyFill` and `lazyChain`: reading the hash of a view whose slot is empty gives the hash that an eager slot has,
//   also when the object holds a view with an empty slot, and at the top of a chain of 200,000 links. The slot of a
//   view read alone, of the view held in the object, and at the top of the chain is then filled with that hash.
//   Comparing views fills their empty slots; the numbers are not checked against eager ones.
// - `equality`: `==` between views, between a view and a wrapper, and on values that hold them.
// - `kernels`: which form `FNV.hashed` gives, and that `FNV.value` gives back the word it was made from.
// - `strings`: which form `FNV.hashed` gives for Strings, short and long, and for a rope; that `FNV.value` gives back
//   the word for the long ones and the rope; and the hash and equality of views, some of them also after collections.
//
// Among what is not tested: a `Record` with a hash slot; a slotted `Custom` of more than two fields in a collection;
// the semi-space nursery with major collections; whether the collections move or tenure the objects; and whether they
// put the new address in each view, because a word left with the old address may still lead to the object through its
// forward header.

#include "HashSlotViewTest.hpp"

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "RuntimeExports.h"
#include "StringOps.hpp"
#include "TestHelpers.hpp"
#include "ValueHash.hpp"
#include "../../elm-kernel/src/KernelExports.h"

// Declared here because no header that this file includes declares them. `PermanentSpace.hpp` has the contract of the
// first, and `FNVExports.cpp` those of the other two.
extern "C" std::uint64_t eco_caf_promote(std::uint64_t bits, std::uint64_t* slot);
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed(Elm::HPtr value);
extern "C" Elm::HPtr Eco_Kernel_FNV_value(Elm::HPtr hashedValue);

using namespace Elm;

namespace {

/// The position in a word of the lowest bit of the constructor index. The bits below it are the address.
constexpr unsigned kTagShift = 43;

/// Returns `p` in the form that the C functions of the runtime and kernels take.
HPtr hp(HPointer p) { return HPtr::fromBits(hpBits(p)); }
/// Returns the word `h`, as a C function returned it, as an `HPointer`.
HPointer ptr(HPtr h) { return hpFromBits(h.toBits()); }
/// Returns the value hash of `p`. For a view or a wrapper that is its stored hash. May fill empty hash slots.
int64_t valueHash(HPointer p) { return eco_hash_value(hp(p)); }
/// Returns whether `a == b` in Elm, as the kernel for `==` decides it. May fill empty hash slots.
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }

/// Returns the word `p` with the constructor index `idx`. `p` must not have an index yet, because the two would be
/// combined.
HPointer withTag(HPointer p, u32 idx) { return hpFromBits(hpBits(p) | (static_cast<u64>(idx) << kTagShift)); }
/// Returns the view of the object `p` refers to, which must have a hash slot. A constructor index in `p` is kept.
HPointer viewOf(HPointer p) { return hpFromBits(hpBits(p) | VIEW_BIT); }

/// Returns a new String of the characters of `s`, which must be ASCII. A GC point unless `s` is empty.
HPointer str(const std::string& s) { return alloc::allocString(std::u16string(s.begin(), s.end())); }

/// Returns a copy of the `Custom` `plain` that has a hash slot. The slot holds the hash of the word `plain`, with any
/// constructor index in it, or 0 if `lazy` is true.
///
/// The word returned has no constructor index. If `plain` has one, the caller must add the same one for the hash to be
/// right. A GC point: `plain` must be a variable that the caller has rooted.
HPointer slottedCopy(HPointer& plain, bool lazy = false) {
    const u32 h = lazy ? 0 : static_cast<u32>(valueHash(plain));
    Custom* src = static_cast<Custom*>(Allocator::instance().resolve(plain));
    const u32 n = src->header.size;
    HPointer out = ptr(eco_alloc_custom_hash_slot(src->ctor, n));
    src = static_cast<Custom*>(Allocator::instance().resolve(plain)); // the allocation may have collected
    Custom* dst = static_cast<Custom*>(Allocator::instance().resolve(out));
    TEST_ASSERT(dst->header.size == n && dst->header.unboxed == src->header.unboxed);
    dst->unboxed = src->unboxed;
    std::memcpy(dst->values, src->values, (size_t(n) + src->header.unboxed) * sizeof(Unboxable));
    *hashSlotPtr(dst) = h;
    return out;
}

/// Returns a new `Custom` of constructor 3 with two fields: a String `text`, and `n` as a raw Int. A GC point.
HPointer smallCustom(const std::string& text, i64 n) {
    return alloc::custom(3, {alloc::boxed(str(text)), alloc::unboxedInt(n)}, std::vector<u8>{0, 1});
}

// ---- Size

/// Checks the size and shape of a slotted `Custom` against the plain one, for each of eight field counts.
///
/// All fields are raw Ints. The counts lie on both sides of two points where an object needs one more extension kind
/// word. These words, between the fields and the slot, hold the kinds of the fields after the first 24. An object has
/// none up to 24 fields and one from 25 to 56; here the one of 57 fields has two, and the one of 100 has three.
void sizes() {
    initAllocator();
    RootSet& roots = Allocator::instance().getRootSet();
    for (u32 n : {1u, 2u, 23u, 24u, 25u, 56u, 57u, 100u}) {
        std::vector<Unboxable> vals(n);
        for (u32 i = 0; i < n; ++i) vals[i] = alloc::unboxedInt(i);
        HPointer plain = alloc::custom(1, vals, std::vector<u8>(n, 1));
        roots.addRoot(&plain);
        HPointer slotted = slottedCopy(plain);
        roots.addRoot(&slotted);
        Header* ph = getHeader(Allocator::instance().resolve(plain));
        Header* sh = getHeader(Allocator::instance().resolve(slotted));
        TEST_ASSERT(!hasHashSlot(ph));
        TEST_ASSERT(hasHashSlot(sh));
        TEST_ASSERT(sh->size == n && sh->unboxed == extWords(n, CUSTOM_HDR_SLOTS));
        TEST_ASSERT(getObjectSizeFromHeader(sh) == getObjectSizeFromHeader(ph) + 8);
        TEST_ASSERT(getObjectSizeFromHeader(ph) == wideByteSize(Tag_Custom, n));
        TEST_ASSERT(reinterpret_cast<char*>(hashSlotPtr(sh)) + 8 ==
                    reinterpret_cast<char*>(sh) + getObjectSizeFromHeader(sh));
        TEST_ASSERT(valueHash(plain) == valueHash(slotted));
        TEST_ASSERT(equal(plain, slotted));
        roots.removeRoot(&slotted);
        roots.removeRoot(&plain);
    }
}

// ---- Views through collections and CAF promotion

/// Returns whether `bits` is a view with the constructor index `idx` of the object `same` refers to, and that object
/// is a slotted `Custom` whose slot holds `hash` and whose two fields are the String `text` and the Int 42.
///
/// The first thing found wrong is printed to stderr after `where`, or the first two if they are the view bit and the
/// index. A wrong Int is not printed.
bool namesView(Allocator& a, u64 bits, u32 idx, u32 hash, const std::string& text, HPointer same, const char* where) {
    bool ok = true;
    if (!isViewBits(bits)) { std::fprintf(stderr, "  %s: view bit lost (0x%016llx)\n", where, (unsigned long long)bits); ok = false; }
    if (wordTag(bits) != idx) { std::fprintf(stderr, "  %s: tag %u, expected %u\n", where, wordTag(bits), idx); ok = false; }
    if (!ok) return false;
    void* obj = a.resolve(hpFromBits(bits));
    if (obj != a.resolve(same)) {
        std::fprintf(stderr, "  %s: names %p, but the object is now at %p\n", where, obj, a.resolve(same));
        return false;
    }
    if (!hasHashSlot(getHeader(obj)) || static_cast<u32>(*hashSlotPtr(obj)) != hash) {
        std::fprintf(stderr, "  %s: slot flag or hash lost\n", where);
        return false;
    }
    void* s = a.resolve(static_cast<Custom*>(obj)->values[0].p);
    if (StringOps::toStdU16String(s) != std::u16string(text.begin(), text.end())) {
        std::fprintf(stderr, "  %s: wrong field text\n", where);
        return false;
    }
    return static_cast<Custom*>(obj)->values[1].i == 42;
}

/// Checks that views in four places survive `collect`, which is called once and should run the collections under test.
///
/// The places are a root, two fields of one rooted `Custom`, and a JIT root, which is a root that is a bare 64-bit
/// word. The view in the JIT root and one of those in the fields have a constructor index. During `collect` the views
/// are the only references to the slotted objects. The plain objects they were copied from stay rooted, and share
/// their Strings.
///
/// Afterwards each view must pass `namesView`, and each plain object must still have the hash that was stored.
/// `FNV.value` of the view in the root must be the view's word without the view bit, and that view must have the stored
/// hash and equal a wrapper of the plain value.
void scenario(Allocator& a, const std::function<void(Allocator&)>& collect) {
    RootSet& roots = a.getRootSet();
    std::vector<std::string> texts = {"in a root slot", "in a Custom field", "in a JIT root", "tagged, in a field"};
    std::vector<u32> tags = {0, 0, 5, 9};
    std::vector<HPointer> plain(texts.size()), slotted(texts.size());
    std::vector<u32> hashes(texts.size());
    for (size_t i = 0; i < texts.size(); ++i) {
        plain[i] = withTag(smallCustom(texts[i], 42), tags[i]);
        roots.addRoot(&plain[i]);
        slotted[i] = slottedCopy(plain[i]);
        roots.addRoot(&slotted[i]);
        hashes[i] = static_cast<u32>(*hashSlotPtr(a.resolve(slotted[i])));
    }
    HPointer rootSlot = viewOf(slotted[0]);
    roots.addRoot(&rootSlot);
    HPointer holder = alloc::custom(0, {alloc::boxed(viewOf(slotted[1])), alloc::boxed(viewOf(withTag(slotted[3], tags[3])))},
                                    std::vector<u8>{0, 0});
    roots.addRoot(&holder);
    uint64_t jitSlot = hpBits(viewOf(withTag(slotted[2], tags[2])));
    roots.addJitRoot(&jitSlot);

    // From here only the views keep the slotted objects alive.
    for (size_t i = 0; i < texts.size(); ++i) roots.removeRoot(&slotted[i]);
    collect(a);
    // Each of these is the address in the view word that `namesView` is given with it, so its comparison of the two
    // addresses cannot fail.
    HPointer s0 = hpFromBits(hpBits(rootSlot) & ((1ULL << kTagShift) - 1));
    Custom* hc = static_cast<Custom*>(a.resolve(holder));
    HPointer s1 = hpFromBits(hpBits(hc->values[0].p) & ((1ULL << kTagShift) - 1));
    HPointer s3 = hpFromBits(hpBits(hc->values[1].p) & ((1ULL << kTagShift) - 1));
    HPointer s2 = hpFromBits(jitSlot & ((1ULL << kTagShift) - 1));

    bool ok = true;
    ok &= namesView(a, hpBits(rootSlot), tags[0], hashes[0], texts[0], s0, "root slot");
    ok &= namesView(a, hpBits(hc->values[0].p), tags[1], hashes[1], texts[1], s1, "Custom field");
    ok &= namesView(a, jitSlot, tags[2], hashes[2], texts[2], s2, "JIT root");
    ok &= namesView(a, hpBits(hc->values[1].p), tags[3], hashes[3], texts[3], s3, "tagged Custom field");
    for (size_t i = 0; i < texts.size(); ++i) ok &= valueHash(plain[i]) == hashes[i];
    ok &= hpBits(ptr(Eco_Kernel_FNV_value(hp(rootSlot)))) == stripView(hpBits(rootSlot));
    ok &= valueHash(rootSlot) == hashes[0];
    ok &= equal(rootSlot, ptr(Eco_Kernel_FNV_hashed(hp(plain[0]))));

    roots.removeJitRoot(&jitSlot);
    roots.removeRoot(&holder);
    roots.removeRoot(&rootSlot);
    for (auto& p : plain) roots.removeRoot(&p);
    TEST_ASSERT(ok);
}

/// Runs one minor collection.
void minorOnce(Allocator& a) { a.minorGC(); }
/// Runs four minor collections. In a region nursery with the default promotion age that is one more than
/// `promoteToOldGen` runs to move an object to the old generation.
void minorUntilTenured(Allocator& a) { for (int i = 0; i < 4; ++i) a.minorGC(); }
/// Runs a minor and then a major collection, twice.
void minorThenMajor(Allocator& a) {
    a.minorGC();
    a.majorGC();
    a.minorGC();
    a.majorGC();
}

/// Checks that `eco_caf_promote`, which copies the value of a CAF (a top-level constant) into permanent space, keeps
/// the view bit and the slot's hash, both when the value is itself a view and when a field of it is one.
///
/// Whether anything was copied is not checked. The checks also hold if the function returns the word it was given,
/// as it does when promotion is turned off.
void cafPromotion() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer plain = smallCustom("in a CAF", 42);
    roots.addRoot(&plain);
    HPointer slotted = slottedCopy(plain);
    roots.addRoot(&slotted);
    const u32 h = static_cast<u32>(valueHash(plain));
    HPointer holder = alloc::custom(0, {alloc::boxed(viewOf(slotted))}, std::vector<u8>{0});
    std::uint64_t slot = 0;
    const std::uint64_t out = eco_caf_promote(hpBits(viewOf(slotted)), &slot);
    bool ok = isViewBits(out) && hasHashSlot(getHeader(a.resolve(hpFromBits(out))));
    ok &= static_cast<u32>(*hashSlotPtr(a.resolve(hpFromBits(out)))) == h;
    std::uint64_t slot2 = 0;
    const std::uint64_t outH = eco_caf_promote(hpBits(holder), &slot2);
    const u64 f = hpBits(static_cast<Custom*>(a.resolve(hpFromBits(outH)))->values[0].p);
    ok &= isViewBits(f) && static_cast<u32>(*hashSlotPtr(a.resolve(hpFromBits(f)))) == h;
    roots.removeRoot(&slotted);
    roots.removeRoot(&plain);
    TEST_ASSERT(ok);
}

// ---- Hashing

/// Checks the hash of a view against those of a wrapper, of the plain value, and of the slotted object not viewed.
void walker() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer plain = withTag(smallCustom("walk", 42), 2);
    roots.addRoot(&plain);
    HPointer slotted = withTag(slottedCopy(plain), 2);
    roots.addRoot(&slotted);
    HPointer view = viewOf(slotted);
    roots.addRoot(&view);
    HPointer wrapper = ptr(Eco_Kernel_FNV_hashed(hp(plain))); // a wrapper: `plain` has no slot
    roots.addRoot(&wrapper);
    TEST_ASSERT(getHeader(a.resolve(wrapper))->tag == Tag_Hashed);
    // A view against a wrapper, alone and then as a field.
    TEST_ASSERT(valueHash(view) == valueHash(wrapper));
    TEST_ASSERT(valueHash(view) == valueHash(plain));
    HPointer t1 = alloc::tuple2(alloc::boxed(view), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t1);
    HPointer t2 = alloc::tuple2(alloc::boxed(wrapper), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t2);
    TEST_ASSERT(valueHash(t1) == valueHash(t2));
    // The slotted object as a field, not viewed, against the plain one. A field that is a `Hashed` is mixed in as a
    // marker and its stored hash, not as the value itself, and here that gives another hash.
    HPointer t3 = alloc::tuple2(alloc::boxed(slotted), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t3);
    HPointer t4 = alloc::tuple2(alloc::boxed(plain), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t4);
    TEST_ASSERT(valueHash(t3) == valueHash(t4));
    TEST_ASSERT(valueHash(t3) != valueHash(t1));
    // A wrong number in the slot shows that the view is hashed by its slot, not by its value.
    *hashSlotPtr(a.resolve(slotted)) ^= 1u;
    TEST_ASSERT(valueHash(view) == (valueHash(wrapper) ^ 1));
    TEST_ASSERT(valueHash(t1) != valueHash(t2));
    *hashSlotPtr(a.resolve(slotted)) ^= 1u;
    for (HPointer* r : {&t4, &t3, &t2, &t1, &wrapper, &view, &slotted, &plain}) roots.removeRoot(r);
}

// ---- Slots left empty until the hash is first read

/// Returns the number in the hash slot of the `Custom` `p`, which must have one. Does not fill it.
u32 slotOf(HPointer p) { return static_cast<u32>(*hashSlotPtr(Allocator::instance().resolve(p))); }

/// Checks that reading the hash of a view whose slot is empty gives the hash that an eager slot holds, also when the
/// view's object holds a view whose slot is empty too, and that comparing views fills their empty slots.
///
/// The slot of the view read alone, and that of the inner view, must then hold the right hash. The slot of the outer
/// view is not looked at after the read, and that the inner one is filled first is not checked directly. After the
/// comparisons the slots must not be 0, and those of the two equal values must hold the same number, which is not
/// checked against an eager one.
void lazyFill() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    // Reading the hash of one view.
    HPointer plain = withTag(smallCustom("lazy", 7), 2);
    roots.addRoot(&plain);
    HPointer lazy = withTag(slottedCopy(plain, true), 2);
    roots.addRoot(&lazy);
    TEST_ASSERT(slotOf(lazy) == 0);
    TEST_ASSERT(valueHash(viewOf(lazy)) == valueHash(plain));
    TEST_ASSERT(slotOf(lazy) == static_cast<u32>(valueHash(plain)));
    // A view inside a view, both empty, against the same value built with eager slots.
    HPointer innerPlain = smallCustom("inner", 1);
    roots.addRoot(&innerPlain);
    HPointer innerLazy = slottedCopy(innerPlain, true);
    roots.addRoot(&innerLazy);
    HPointer innerEager = slottedCopy(innerPlain);
    roots.addRoot(&innerEager);
    HPointer outerPlainL = alloc::custom(4, {alloc::boxed(viewOf(innerLazy)), alloc::unboxedInt(2)}, std::vector<u8>{0, 1});
    roots.addRoot(&outerPlainL);
    HPointer outerLazy = slottedCopy(outerPlainL, true);
    roots.addRoot(&outerLazy);
    HPointer outerPlainE = alloc::custom(4, {alloc::boxed(viewOf(innerEager)), alloc::unboxedInt(2)}, std::vector<u8>{0, 1});
    roots.addRoot(&outerPlainE);
    HPointer outerEager = slottedCopy(outerPlainE);
    roots.addRoot(&outerEager);
    TEST_ASSERT(slotOf(innerLazy) == 0 && slotOf(outerLazy) == 0);
    TEST_ASSERT(valueHash(viewOf(outerLazy)) == static_cast<int64_t>(slotOf(outerEager)));
    TEST_ASSERT(slotOf(innerLazy) == slotOf(innerEager));
    // Comparing views whose slots are empty.
    HPointer twinPlain = smallCustom("lazy", 7);
    roots.addRoot(&twinPlain);
    HPointer twin = slottedCopy(twinPlain, true);
    roots.addRoot(&twin);
    HPointer otherPlain = smallCustom("lazy", 8);
    roots.addRoot(&otherPlain);
    HPointer other = slottedCopy(otherPlain, true);
    roots.addRoot(&other);
    HPointer fresh = slottedCopy(plain, true); // untagged, like `twin`
    roots.addRoot(&fresh);
    TEST_ASSERT(equal(viewOf(fresh), viewOf(twin)));
    TEST_ASSERT(!equal(viewOf(fresh), viewOf(other)));
    TEST_ASSERT(slotOf(twin) != 0 && slotOf(other) != 0 && slotOf(fresh) == slotOf(twin));
    for (HPointer* r : {&fresh, &other, &otherPlain, &twin, &twinPlain, &outerEager, &outerPlainE, &outerLazy,
                        &outerPlainL, &innerEager, &innerLazy, &innerPlain, &lazy, &plain})
        roots.removeRoot(r);
}

/// Checks that one read of the hash at the top of a long chain, in which each object holds a view of the one before and
/// every slot is empty, gives the hash of the same chain built with eager slots.
///
/// Filling the slots by a recursive call for each link would nest 200,000 calls and could overflow the stack. Of the
/// slots, only the top one is looked at afterwards.
void lazyChain() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer endPlain = smallCustom("end", 0);
    roots.addRoot(&endPlain);
    HPointer lazyTop = slottedCopy(endPlain, true);
    roots.addRoot(&lazyTop);
    HPointer eagerTop = slottedCopy(endPlain);
    roots.addRoot(&eagerTop);
    HPointer plain = endPlain;
    roots.addRoot(&plain);
    for (i64 i = 1; i <= 200000; ++i) {
        plain = alloc::custom(5, {alloc::boxed(viewOf(lazyTop)), alloc::unboxedInt(i)}, std::vector<u8>{0, 1});
        lazyTop = slottedCopy(plain, true);
        plain = alloc::custom(5, {alloc::boxed(viewOf(eagerTop)), alloc::unboxedInt(i)}, std::vector<u8>{0, 1});
        eagerTop = slottedCopy(plain);
    }
    TEST_ASSERT(slotOf(lazyTop) == 0);
    TEST_ASSERT(valueHash(viewOf(lazyTop)) == static_cast<int64_t>(slotOf(eagerTop)));
    TEST_ASSERT(slotOf(lazyTop) == slotOf(eagerTop));
    for (HPointer* r : {&plain, &eagerTop, &endPlain, &lazyTop}) roots.removeRoot(r);
}

// ---- Equality

/// Checks `==` between views, between a view and a wrapper, and between `Custom`s that hold them, for equal and for
/// unequal values, and with the numbers in the slots changed to be equal for unequal values and the reverse.
void equality() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer p1 = withTag(smallCustom("eq", 42), 1);
    roots.addRoot(&p1);
    HPointer p2 = withTag(smallCustom("eq", 42), 1);
    roots.addRoot(&p2);
    HPointer p3 = withTag(smallCustom("other", 42), 1);
    roots.addRoot(&p3);
    HPointer v1 = viewOf(withTag(slottedCopy(p1), 1));
    roots.addRoot(&v1);
    HPointer v2 = viewOf(withTag(slottedCopy(p2), 1));
    roots.addRoot(&v2);
    HPointer v3 = viewOf(withTag(slottedCopy(p3), 1));
    roots.addRoot(&v3);
    HPointer w2 = ptr(Eco_Kernel_FNV_hashed(hp(p2)));
    roots.addRoot(&w2);
    HPointer w3 = ptr(Eco_Kernel_FNV_hashed(hp(p3)));
    roots.addRoot(&w3);
    TEST_ASSERT(equal(v1, v1));
    TEST_ASSERT(equal(v1, v2));   // two views of equal values
    TEST_ASSERT(equal(v1, w2));   // a view and a wrapper
    TEST_ASSERT(equal(w2, v1));
    TEST_ASSERT(!equal(v1, v3));
    TEST_ASSERT(!equal(v1, w3));
    // The slots are made to hold wrong numbers. If two hashes are equal, the values decide. If they differ, the views
    // are unequal although the values are equal.
    Custom* c3 = static_cast<Custom*>(a.resolve(v3));
    const u64 saved = *hashSlotPtr(c3);
    *hashSlotPtr(c3) = *hashSlotPtr(a.resolve(v1));
    TEST_ASSERT(!equal(v1, v3));
    *hashSlotPtr(c3) = saved;
    Custom* c2 = static_cast<Custom*>(a.resolve(v2));
    *hashSlotPtr(c2) ^= 1u;
    TEST_ASSERT(!equal(v1, v2));
    *hashSlotPtr(c2) ^= 1u;
    // Views and a wrapper as fields.
    HPointer r1 = alloc::custom(0, {alloc::boxed(v1)}, std::vector<u8>{0});
    roots.addRoot(&r1);
    HPointer r2 = alloc::custom(0, {alloc::boxed(w2)}, std::vector<u8>{0});
    roots.addRoot(&r2);
    HPointer r3 = alloc::custom(0, {alloc::boxed(v3)}, std::vector<u8>{0});
    roots.addRoot(&r3);
    TEST_ASSERT(equal(r1, r2));
    TEST_ASSERT(!equal(r1, r3));
    // The slotted object, not viewed, against a plain one.
    TEST_ASSERT(equal(hpFromBits(stripView(hpBits(v1))), p2));
    for (HPointer* r : {&r3, &r2, &r1, &w3, &w2, &v3, &v2, &v1, &p3, &p2, &p1}) roots.removeRoot(r);
}

// ---- `FNV.hashed` and `FNV.value`

/// Checks which form of `Hashed` the kernel for `FNV.hashed` gives for a slotted `Custom`, for a view and for a plain
/// `Custom`, and that the kernel for `FNV.value` gives back the word each was made from, constructor index included.
void kernels() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer plain = withTag(smallCustom("k", 42), 4);
    roots.addRoot(&plain);
    HPointer slotted = withTag(slottedCopy(plain), 4);
    roots.addRoot(&slotted);
    // A slotted object gives a view.
    HPointer v = ptr(Eco_Kernel_FNV_hashed(hp(slotted)));
    roots.addRoot(&v);
    TEST_ASSERT(hpBits(v) == (hpBits(slotted) | VIEW_BIT));
    TEST_ASSERT(hpBits(ptr(Eco_Kernel_FNV_value(hp(v)))) == hpBits(slotted));
    TEST_ASSERT(eco_hash_value(hp(v)) == valueHash(plain));
    // A view gives a wrapper that holds the view, because its word has the view bit already.
    HPointer vv = ptr(Eco_Kernel_FNV_hashed(hp(v)));
    roots.addRoot(&vv);
    TEST_ASSERT(!isViewBits(hpBits(vv)) && getHeader(a.resolve(vv))->tag == Tag_Hashed);
    TEST_ASSERT(hpBits(ptr(Eco_Kernel_FNV_value(hp(vv)))) == hpBits(v));
    // A plain object gives a wrapper.
    HPointer w = ptr(Eco_Kernel_FNV_hashed(hp(plain)));
    roots.addRoot(&w);
    TEST_ASSERT(getHeader(a.resolve(w))->tag == Tag_Hashed);
    TEST_ASSERT(hpBits(ptr(Eco_Kernel_FNV_value(hp(w)))) == hpBits(plain));
    for (HPointer* r : {&w, &vv, &v, &slotted, &plain}) roots.removeRoot(r);
}

// ---- Strings

/// Returns a new wrapper that holds `value`, any boxed value, and says that its hash is `hash`. A GC point; `value`
/// need not be rooted.
///
/// It gives a wrapper of a String that has a hash slot, for which `FNV.hashed` gives a view.
HPointer handWrapper(u32 hash, HPointer value) {
    uint64_t roots[1];
    std::memcpy(&roots[0], &value, sizeof(value));
    auto* h = static_cast<ElmHashed*>(eco_alloc_with_roots(Tag_Hashed, sizeof(ElmHashed), roots, 1, 0x1));
    h->hash = hash;
    h->reserved = 0;
    std::memcpy(&h->value, &roots[0], sizeof(h->value));
    return Allocator::instance().wrap(h);
}

/// Returns `n` lowercase letters that depend only on `seed` and their position. The shorter of two results with the
/// same `seed` is therefore the start of the longer.
std::string units(size_t n, char seed) {
    std::string s(n, 'a');
    for (size_t i = 0; i < n; ++i) s[i] = static_cast<char>('a' + (i * 7 + seed) % 26);
    return s;
}

/// Checks `FNV.hashed` of Strings, and the hash, equality and survival of the views it gives.
///
/// The Strings are one of 31 units, which is too short to have a hash slot unless it is asked for; one of 5 units
/// built with a slot and one without; two equal ones of 32 units, the shortest that always have a slot; one of 10,000
/// units; and a rope of two halves with the same 10,000 units. The view of the String of 5 units is checked after a
/// minor collection. The views of the first String of 32 units, of the one of 10,000 and of the rope are checked after
/// a further minor and a major one, but then only for the view bit, and that the view and the String, which are one
/// object, have the same hash.
void strings() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer s31 = str(units(31, 1));
    roots.addRoot(&s31);
    HPointer s32 = str(units(32, 2));
    roots.addRoot(&s32);
    HPointer s32b = str(units(32, 2));
    roots.addRoot(&s32b);
    HPointer big = str(units(10000, 3));
    roots.addRoot(&big);
    HPointer left = str(units(5000, 3));
    roots.addRoot(&left);
    HPointer right = str(std::string(units(10000, 3), 5000));
    roots.addRoot(&right);
    HPointer rope = StringOps::makeRope(left, right);
    roots.addRoot(&rope);
    TEST_ASSERT(getHeader(a.resolve(rope))->tag == Tag_StringRope);

    // 31 units give a wrapper.
    HPointer w31 = ptr(Eco_Kernel_FNV_hashed(hp(s31)));
    roots.addRoot(&w31);
    TEST_ASSERT(!isViewBits(hpBits(w31)) && getHeader(a.resolve(w31))->tag == Tag_Hashed);
    // A short String with a slot gives a view, which equals the wrapper of the same String without one and has the same
    // hash.
    const std::string u5 = units(5, 4);
    HPointer s5 = StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(u5.data()), 5, /*slot=*/true);
    roots.addRoot(&s5);
    HPointer p5 = str(u5);
    roots.addRoot(&p5);
    HPointer v5 = ptr(Eco_Kernel_FNV_hashed(hp(s5)));
    roots.addRoot(&v5);
    HPointer w5 = ptr(Eco_Kernel_FNV_hashed(hp(p5)));
    roots.addRoot(&w5);
    TEST_ASSERT(hpBits(v5) == (hpBits(s5) | VIEW_BIT));
    TEST_ASSERT(!isViewBits(hpBits(w5)));
    TEST_ASSERT(valueHash(v5) == valueHash(w5) && eco_hashed_view_hash(hp(v5)) == valueHash(p5));
    TEST_ASSERT(equal(v5, w5) && equal(w5, v5));
    a.minorGC();
    TEST_ASSERT(isViewBits(hpBits(v5)) && valueHash(v5) == valueHash(p5) && equal(v5, w5));
    for (HPointer* r : {&w5, &v5, &p5, &s5}) roots.removeRoot(r);
    // The long Strings and the rope give views, and their slots are filled.
    std::vector<HPointer*> longs = {&s32, &big, &rope};
    std::vector<HPointer> views(longs.size());
    for (size_t i = 0; i < longs.size(); ++i) {
        views[i] = ptr(Eco_Kernel_FNV_hashed(hp(*longs[i])));
        roots.addRoot(&views[i]);
        TEST_ASSERT(hpBits(views[i]) == (hpBits(*longs[i]) | VIEW_BIT));
        TEST_ASSERT(*stringHashSlot(a.resolve(*longs[i])) != 0);
        TEST_ASSERT(valueHash(views[i]) == valueHash(*longs[i]));
        TEST_ASSERT(hpBits(ptr(Eco_Kernel_FNV_value(hp(views[i])))) == hpBits(*longs[i]));
        TEST_ASSERT(eco_hashed_view_hash(hp(views[i])) == valueHash(*longs[i]));
    }
    // The 10,000 units in one piece against the rope, then two Strings of 32 units, then a view against a wrapper,
    // alone and as a field.
    TEST_ASSERT(valueHash(views[1]) == valueHash(views[2]));
    TEST_ASSERT(equal(views[1], views[2]));
    HPointer v32b = ptr(Eco_Kernel_FNV_hashed(hp(s32b)));
    roots.addRoot(&v32b);
    TEST_ASSERT(equal(views[0], v32b));
    HPointer wrap32 = handWrapper(static_cast<u32>(valueHash(s32)), s32b);
    roots.addRoot(&wrap32);
    TEST_ASSERT(equal(views[0], wrap32));
    TEST_ASSERT(equal(wrap32, views[0]));
    TEST_ASSERT(!equal(views[0], views[1]));
    HPointer t1 = alloc::tuple2(alloc::boxed(views[0]), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t1);
    HPointer t2 = alloc::tuple2(alloc::boxed(wrap32), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t2);
    TEST_ASSERT(valueHash(t1) == valueHash(t2));
    a.minorGC();
    a.majorGC();
    for (size_t i = 0; i < longs.size(); ++i) {
        TEST_ASSERT(isViewBits(hpBits(views[i])));
        TEST_ASSERT(valueHash(views[i]) == valueHash(*longs[i]));
    }
    for (HPointer* r : {&t2, &t1, &wrap32, &v32b}) roots.removeRoot(r);
    for (auto& v : views) roots.removeRoot(&v);
    for (HPointer* r : {&w31, &rope, &right, &left, &big, &s32b, &s32, &s31}) roots.removeRoot(r);
}

/// Checks the position of the view bit and of `kHashSlotFlag`, and that the functions on words treat the view bit and
/// the constructor index as separate from the address. No heap is used.
void layout() {
    TEST_ASSERT(VIEW_BIT == (1ULL << 53));
    TEST_ASSERT(hpFromBits(VIEW_BIT).padding == 1);
    TEST_ASSERT((WORD_KEEP_MASK & ((1ULL << kTagShift) - 1)) == 0);
    const u64 w = 0x1000ULL | (7ULL << kTagShift) | VIEW_BIT;
    TEST_ASSERT(reinterpret_cast<u64>(hpToAddr(hpFromBits(w))) == 0x1000ULL);
    TEST_ASSERT(hpBits(retarget(hpFromBits(w), reinterpret_cast<void*>(0x2000))) ==
                (0x2000ULL | (7ULL << kTagShift) | VIEW_BIT));
    TEST_ASSERT(wordTag(w) == 7);
    TEST_ASSERT(kHashSlotFlag == (1u << 14));
}

} // namespace

void registerHashSlotViewTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("HashSlotView: word layout of the view bit", layout));
    suite.add(Testing::UnitTest("HashSlotView: a slotted Custom is 8 bytes longer, plain otherwise", sizes));
    suite.add(Testing::UnitTest("HashSlotView: serial legacy minor keeps views", [] {
        HeapConfig cfg;
        cfg.gc_minor_threads = 1;
        scenario(initLegacyAllocator(cfg), minorOnce);
    }));
    suite.add(Testing::UnitTest("HashSlotView: parallel legacy minor keeps views", [] {
        HeapConfig cfg;
        cfg.gc_minor_threads = 4;
        cfg.minor_parallel_min_bytes = 0;
        scenario(initLegacyAllocator(cfg), minorOnce);
    }));
    suite.add(Testing::UnitTest("HashSlotView: region minor keeps views", [] { scenario(initAllocator(), minorOnce); }));
    suite.add(Testing::UnitTest("HashSlotView: region minors through tenuring keep views", [] {
        scenario(initAllocator(), minorUntilTenured);
    }));
    suite.add(Testing::UnitTest("HashSlotView: major collections keep views", [] {
        scenario(initAllocator(), minorThenMajor);
    }));
    suite.add(Testing::UnitTest("HashSlotView: CAF promotion keeps views", cafPromotion));
    suite.add(Testing::UnitTest("HashSlotView: a view hashes as a wrapper, a slotted object as plain", walker));
    suite.add(Testing::UnitTest("HashSlotView: == over views and wrappers", equality));
    suite.add(Testing::UnitTest("HashSlotView: an empty slot is filled on first read, children first", lazyFill));
    suite.add(Testing::UnitTest("HashSlotView: a 200,000-long chain of empty slots fills iteratively", lazyChain));
    suite.add(Testing::UnitTest("HashSlotView: FNV.hashed views slotted objects, FNV.value strips", kernels));
    suite.add(Testing::UnitTest("HashSlotView: a String with a slot (32+ units, a rope, a flagged short one) is its own Hashed", strings));
}
