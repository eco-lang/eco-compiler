/**
 * Hash-slotted objects and `Hashed` views (plans/hashed-self-hashing-constructors.md Phase 1; HEAP_089,
 * HEAP_090, HEAP_091).
 *
 * A Custom built as a `Hash.Hashed` carries its value hash in a slot after its fields and extension kind
 * words (`refcount` bit 14), and is referred to as a `Hashed` by its word with bit 53 set, a view. These
 * tests check: the size the collectors copy counts the slot; every collection keeps the view bit (and a
 * tagged union's bits 43-52 under it) on root slots, fields and JIT roots, and keeps the slot; the walker
 * hashes a view as it hashes a wrapper of the same value, and a slotted object reached plainly as the plain
 * value; `==` compares views and wrappers by hash, then value; and `FNV.hashed` / `FNV.value` make and
 * read views. A slot may also start empty (0) and be filled the first time its hash is read: the filled
 * hash is the one an eager slot holds, children's empty slots are filled first, a chain of 200,000 empty
 * views fills without deep recursion, and `==` fills empty slots before comparing them.
 */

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
#include "../../elm-kernel-cpp/src/KernelExports.h"

extern "C" std::uint64_t eco_caf_promote(std::uint64_t bits, std::uint64_t* slot);
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed(Elm::HPtr value);
extern "C" Elm::HPtr Eco_Kernel_FNV_value(Elm::HPtr hashedValue);

using namespace Elm;

namespace {

constexpr unsigned kTagShift = 43;

HPtr hp(HPointer p) { return HPtr::fromBits(hpBits(p)); }
HPointer ptr(HPtr h) { return hpFromBits(h.toBits()); }
int64_t valueHash(HPointer p) { return eco_hash_value(hp(p)); }
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }

HPointer withTag(HPointer p, u32 idx) { return hpFromBits(hpBits(p) | (static_cast<u64>(idx) << kTagShift)); }
HPointer viewOf(HPointer p) { return hpFromBits(hpBits(p) | VIEW_BIT); }

HPointer str(const std::string& s) { return alloc::allocString(std::u16string(s.begin(), s.end())); }

// Returns a hash-slotted copy of the Custom `plain` (whose word may be tagged), with its slot holding the
// hash of `plain`'s word, as `Hash.hashed` of a constructor stores it. The result is untagged; tag it as
// `plain` is. `plain` must be rooted by the caller.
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

// `Ctor 7 "text" 42`: a boxed String and an unboxed Int.
HPointer smallCustom(const std::string& text, i64 n) {
    return alloc::custom(3, {alloc::boxed(str(text)), alloc::unboxedInt(n)}, std::vector<u8>{0, 1});
}

// ---- HEAP_090: size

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
        // The slot is the last word: after the fields and the K kind words.
        TEST_ASSERT(reinterpret_cast<char*>(hashSlotPtr(sh)) + 8 ==
                    reinterpret_cast<char*>(sh) + getObjectSizeFromHeader(sh));
        // Field reads and the walker see the plain value.
        TEST_ASSERT(valueHash(plain) == valueHash(slotted));
        TEST_ASSERT(equal(plain, slotted));
        roots.removeRoot(&slotted);
        roots.removeRoot(&plain);
    }
}

// ---- HEAP_091: the view bit survives every collection

// Returns whether `bits` is a view word tagged `idx` of a slotted Custom at the address `same` names, whose
// slot holds `hash` and whose String field reads `text`.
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

    // Only the views keep the slotted objects alive from here on: the untagged roots go.
    for (size_t i = 0; i < texts.size(); ++i) roots.removeRoot(&slotted[i]);
    collect(a);
    // Re-root the slotted objects through the views, to name them in the checks.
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
    // The kernels still read the views, and the hash is still the plain value's.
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

void minorOnce(Allocator& a) { a.minorGC(); }
void minorUntilTenured(Allocator& a) { for (int i = 0; i < 4; ++i) a.minorGC(); }
void minorThenMajor(Allocator& a) {
    a.minorGC();
    a.majorGC();
    a.minorGC();
    a.majorGC();
}

// A CAF value holding a view is copied into permanent space with the view bit, on a field and on the root.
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

// ---- the walker (definition v5 unchanged)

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
    // (a) a view hashes as a wrapper of the same value, alone and nested.
    TEST_ASSERT(valueHash(view) == valueHash(wrapper));
    TEST_ASSERT(valueHash(view) == valueHash(plain));
    HPointer t1 = alloc::tuple2(alloc::boxed(view), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t1);
    HPointer t2 = alloc::tuple2(alloc::boxed(wrapper), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t2);
    TEST_ASSERT(valueHash(t1) == valueHash(t2));
    // (b) a slotted object held plainly hashes as the unslotted copy.
    HPointer t3 = alloc::tuple2(alloc::boxed(slotted), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t3);
    HPointer t4 = alloc::tuple2(alloc::boxed(plain), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t4);
    TEST_ASSERT(valueHash(t3) == valueHash(t4));
    TEST_ASSERT(valueHash(t3) != valueHash(t1));
    // (c) the stored hash stands for the value: a view whose slot says otherwise hashes by the slot.
    *hashSlotPtr(a.resolve(slotted)) ^= 1u;
    TEST_ASSERT(valueHash(view) == (valueHash(wrapper) ^ 1));
    TEST_ASSERT(valueHash(t1) != valueHash(t2));
    *hashSlotPtr(a.resolve(slotted)) ^= 1u;
    for (HPointer* r : {&t4, &t3, &t2, &t1, &wrapper, &view, &slotted, &plain}) roots.removeRoot(r);
}

// ---- lazy slots: 0 until the hash is first read

u32 slotOf(HPointer p) { return static_cast<u32>(*hashSlotPtr(Allocator::instance().resolve(p))); }

void lazyFill() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    // (a) an empty slot is filled by the first read with the hash an eager slot holds.
    HPointer plain = withTag(smallCustom("lazy", 7), 2);
    roots.addRoot(&plain);
    HPointer lazy = withTag(slottedCopy(plain, true), 2);
    roots.addRoot(&lazy);
    TEST_ASSERT(slotOf(lazy) == 0);
    TEST_ASSERT(valueHash(viewOf(lazy)) == valueHash(plain));
    TEST_ASSERT(slotOf(lazy) == static_cast<u32>(valueHash(plain)));
    // (b) an empty child slot is filled before its parent's, and the parent hashes as an eager parent.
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
    // (c) == fills empty slots before comparing by them.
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

// (d) A chain of 200,000 views with empty slots, each holding the one before it, fills from one read without
// recursing once per link, and gives the hash of the same chain built with eager slots.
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

// ---- equality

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
    // Equal hashes over unequal values are decided by the values; unequal hashes decide alone.
    Custom* c3 = static_cast<Custom*>(a.resolve(v3));
    const u64 saved = *hashSlotPtr(c3);
    *hashSlotPtr(c3) = *hashSlotPtr(a.resolve(v1));
    TEST_ASSERT(!equal(v1, v3));
    *hashSlotPtr(c3) = saved;
    Custom* c2 = static_cast<Custom*>(a.resolve(v2));
    *hashSlotPtr(c2) ^= 1u;
    TEST_ASSERT(!equal(v1, v2));
    *hashSlotPtr(c2) ^= 1u;
    // Nested: records holding views and wrappers.
    HPointer r1 = alloc::custom(0, {alloc::boxed(v1)}, std::vector<u8>{0});
    roots.addRoot(&r1);
    HPointer r2 = alloc::custom(0, {alloc::boxed(w2)}, std::vector<u8>{0});
    roots.addRoot(&r2);
    HPointer r3 = alloc::custom(0, {alloc::boxed(v3)}, std::vector<u8>{0});
    roots.addRoot(&r3);
    TEST_ASSERT(equal(r1, r2));
    TEST_ASSERT(!equal(r1, r3));
    // A plain value never looks at slots: the slotted object reached plainly equals the plain one.
    TEST_ASSERT(equal(hpFromBits(stripView(hpBits(v1))), p2));
    for (HPointer* r : {&r3, &r2, &r1, &w3, &w2, &v3, &v2, &v1, &p3, &p2, &p1}) roots.removeRoot(r);
}

// ---- the kernels

void kernels() {
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer plain = withTag(smallCustom("k", 42), 4);
    roots.addRoot(&plain);
    HPointer slotted = withTag(slottedCopy(plain), 4);
    roots.addRoot(&slotted);
    // FNV.hashed of a slotted object is its view: the same word with bit 53, nothing allocated.
    HPointer v = ptr(Eco_Kernel_FNV_hashed(hp(slotted)));
    roots.addRoot(&v);
    TEST_ASSERT(hpBits(v) == (hpBits(slotted) | VIEW_BIT));
    TEST_ASSERT(hpBits(ptr(Eco_Kernel_FNV_value(hp(v)))) == hpBits(slotted));
    TEST_ASSERT(eco_hash_value(hp(v)) == valueHash(plain));
    // FNV.hashed of a view is a wrapper (a view's value is never itself viewed), whose value is the view.
    HPointer vv = ptr(Eco_Kernel_FNV_hashed(hp(v)));
    roots.addRoot(&vv);
    TEST_ASSERT(!isViewBits(hpBits(vv)) && getHeader(a.resolve(vv))->tag == Tag_Hashed);
    TEST_ASSERT(hpBits(ptr(Eco_Kernel_FNV_value(hp(vv)))) == hpBits(v));
    // FNV.hashed of an unslotted object is a wrapper.
    HPointer w = ptr(Eco_Kernel_FNV_hashed(hp(plain)));
    roots.addRoot(&w);
    TEST_ASSERT(getHeader(a.resolve(w))->tag == Tag_Hashed);
    TEST_ASSERT(hpBits(ptr(Eco_Kernel_FNV_value(hp(w)))) == hpBits(plain));
    for (HPointer* r : {&w, &vv, &v, &slotted, &plain}) roots.removeRoot(r);
}

// ---- Phase 4: a String with a HEAP_088 slot is its own Hashed

HPointer handWrapper(u32 hash, HPointer value) {
    uint64_t roots[1];
    std::memcpy(&roots[0], &value, sizeof(value));
    auto* h = static_cast<ElmHashed*>(eco_alloc_with_roots(Tag_Hashed, sizeof(ElmHashed), roots, 1, 0x1));
    h->hash = hash;
    h->reserved = 0;
    std::memcpy(&h->value, &roots[0], sizeof(h->value));
    return Allocator::instance().wrap(h);
}

std::string units(size_t n, char seed) {
    std::string s(n, 'a');
    for (size_t i = 0; i < n; ++i) s[i] = static_cast<char>('a' + (i * 7 + seed) % 26);
    return s;
}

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

    // 31 units: no slot, a wrapper.
    HPointer w31 = ptr(Eco_Kernel_FNV_hashed(hp(s31)));
    roots.addRoot(&w31);
    TEST_ASSERT(!isViewBits(hpBits(w31)) && getHeader(a.resolve(w31))->tag == Tag_Hashed);
    // A short String a builder gave a slot (kHashSlotFlag, 4.2): a view, equal to the unslotted String's
    // wrapper and hashing as it does.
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
    // 32 units, 10,000 units and a rope: views, nothing allocated, the slot filled.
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
    // A view hashes as a wrapper would, nested too; equal Strings' views are equal, a rope's view equals a flat
    // String's view of the same units, and a view equals a wrapper of an equal String.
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
    // Views survive collections.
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
