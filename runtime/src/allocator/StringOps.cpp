#include "StringOps.hpp"
#include "RuntimeExports.h"
#if defined(__x86_64__) || defined(_M_X64)
#include <cpuid.h>
#include <immintrin.h>
#endif
#include <cstdlib>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <vector>

namespace Elm {
namespace StringOps {

// ============================================================================
// Hash states given when a String is built
// ============================================================================

BuildHashConfig& buildHashConfig() {
    static BuildHashConfig c;
    return c;
}

u32 slotRaw(void* s) {
    if (!s) return 0;
    u32* slot = stringHashSlot(s);
    return slot ? __atomic_load_n(slot, __ATOMIC_RELAXED) : 0;
}

u32 partRaw(void* s, BuildHashing& bh) {
    if (!s) return crc32c::kEmpty;
    const u32 n = static_cast<Header*>(s)->size;
    if (n == 0) return crc32c::kEmpty;
    u32* slot = stringHashSlot(s);
    if (slot) {
        const u32 v = __atomic_load_n(slot, __ATOMIC_RELAXED);
        if (v != 0) return v;
    }
    if (n < kStringHashSlotMinUnits) {
        // A short slice, view or rope has a slot, and so may a short leaf. Filling it is safe although the String is
        // not new, because the state depends only on the units.
        if (n > bh.budget) return 0;
        bh.budget -= n;
        bh.hashed += n;
        const u32 v = stringRawUncached(s);
        if (slot && v != 0) __atomic_store_n(slot, v, __ATOMIC_RELAXED);
        return v;
    }
    if (!bh.hashUnknown) return 0;
    // `stringRaw` fills the slot too, so that the next build from this part need not read its units.
    bh.hashed += n;
    return stringRaw(s);
}

void ComposeCheck::add(void* s, const BuildHashConfig& hc) {
    if (!s) return;
    const Header* h = static_cast<Header*>(s);
    const u32 n = h->size;
    if (n == 0) return;
    if (n < kStringHashSlotMinUnits) {
        // `slotRaw` is 0 for a String without a slot. A short slice, view, rope or large String has one, and so does
        // a short leaf whose header has `kHashSlotFlag`.
        if (slotRaw(s) != 0) {
            anchors++;
        } else {
            shortUnits += n;
            if (shortUnits > hc.shortBudget) blocked = true;
        }
    } else {
        anchors++;
        if (!hc.hashUnknown && slotRaw(s) == 0) blocked = true;
    }
}

u32 composeRaw(u32 a, u32 b, u64 nb) { return (a != 0 && b != 0) ? crc32c::combine(a, b, nb) : 0; }

HPointer giveBuiltHash(HPointer r, u32 raw, int site, u64 hashed) {
    if (alloc::isEmbeddedConstant(r)) return r;
    void* o = Allocator::resolveFast(r);
    u32* slot = o ? stringHashSlot(o) : nullptr;
    if (!slot) return r;
    if (raw != 0) __atomic_store_n(slot, raw, __ATOMIC_RELAXED);
    if (hashCensusEnabled()) hashCensusNoteBuilt(o, site, raw != 0, hashed);
    return r;
}

// ============================================================================
// Constructors of the forms, and flattening
// ============================================================================

HPointer makeLeafFromBuffer(const u16* data, u32 len) {
    if (len == 0) return alloc::emptyString();
    return alloc::allocString(data, len);
}

HPointer makeSlice(HPointer base, u32 offset, u32 len) {
    if (len == 0) return alloc::emptyString();

    size_t total_size = sizeof(ElmStringSlice);
    total_size = (total_size + 7) & ~7;

    // If the allocation collects, `eco_alloc_with_roots` keeps `base` alive and corrects it in `roots`, so `base` is
    // read back from there. `makeRope` and `makeUtf8View` do the same.
    uint64_t roots[1];
    std::memcpy(&roots[0], &base, sizeof(base));

    void* obj = eco_alloc_with_roots(Tag_StringSlice, total_size, roots, 1, 0x1);
    ElmStringSlice* slc = static_cast<ElmStringSlice*>(obj);
    slc->header.size = len;
    std::memcpy(&slc->base, &roots[0], sizeof(slc->base));
    slc->offset = offset;
    slc->hashSlot = 0;
    return Allocator::instance().wrap(slc);
}

HPointer appendRope(HPointer a, HPointer b) {
    void* ao = Allocator::resolveFast(a);
    void* bo = Allocator::resolveFast(b);
    const u32 la = static_cast<Header*>(ao)->size;
    const u32 lb = static_cast<Header*>(bo)->size;
    auto isRope = [](void* o) { return static_cast<Header*>(o)->tag == Tag_StringRope; };

    if (lb <= kRopeLeafMergeMax && isRope(ao)) {
        ElmStringRope* r = static_cast<ElmStringRope*>(ao);
        HPointer left = r->left;
        void* ro = Allocator::resolveFast(r->right);
        if (ro && !isRope(ro) && static_cast<Header*>(ro)->size + lb <= kRopeLeafMergeMax) {
            Elm::StackRootGuard guard(&left);
            HPointer leaf = append(ro, bo);
            return makeRope(left, leaf);
        }
    }
    if (la <= kRopeLeafMergeMax && isRope(bo)) {
        ElmStringRope* r = static_cast<ElmStringRope*>(bo);
        HPointer right = r->right;
        void* lo = Allocator::resolveFast(r->left);
        if (lo && !isRope(lo) && static_cast<Header*>(lo)->size + la <= kRopeLeafMergeMax) {
            Elm::StackRootGuard guard(&right);
            HPointer leaf = append(ao, lo);
            return makeRope(leaf, right);
        }
    }
    return makeRope(a, b);
}

HPointer makeRope(HPointer left, HPointer right) {
    auto& allocator = Allocator::instance();

    auto sizeOf = [&](HPointer hp) -> u32 {
        if (alloc::isEmptyString(hp)) return 0;
        if (alloc::isEmbeddedConstant(hp)) return 0;
        void* obj = Allocator::resolveFast(hp);
        return obj ? static_cast<Header*>(obj)->size : 0;
    };

    u32 leftLen = sizeOf(left);
    u32 rightLen = sizeOf(right);
    if (leftLen == 0 && rightLen == 0) return alloc::emptyString();
    if (leftLen == 0) return right;
    if (rightLen == 0) return left;

    // The heights and leaf counts are read before the allocation, while the words are still current.
    auto heightLeafOf = [&](HPointer hp) -> std::pair<u32, u32> {
        if (alloc::isEmbeddedConstant(hp)) return {0, 0};
        void* obj = Allocator::resolveFast(hp);
        if (!obj) return {0, 0};
        Tag t = alloc::getTag(obj);
        if (t == Tag_StringRope) {
            ElmStringRope* r = static_cast<ElmStringRope*>(obj);
            return {static_cast<u32>(r->header.unboxed), r->leafCount};
        }
        return {0, 1};
    };

    auto [lh, lc] = heightLeafOf(left);
    auto [rh, rc] = heightLeafOf(right);
    u32 newHeight = std::min<u32>(1 + std::max(lh, rh), kRopeHeightMax);
    u32 newLeafCount = lc + rc;

    // Whatever the configuration says, a long child is never hashed here: a rope is meant to cost little however long
    // its children are.
    u32 raw = 0;
    u64 hashed = 0;
    const BuildHashConfig& hc = buildHashConfig();
    if (hc.compose) {
        BuildHashConfig known = hc;
        known.hashUnknown = false;
        ComposeCheck cc;
        cc.add(Allocator::resolveFast(left), known);
        cc.add(Allocator::resolveFast(right), known);
        if (cc.ok(known)) {
            BuildHashing bh(known);
            const u32 lr = partRaw(Allocator::resolveFast(left), bh);
            raw = lr ? composeRaw(lr, partRaw(Allocator::resolveFast(right), bh), rightLen) : 0;
            hashed = bh.hashed;
        }
    }

    size_t total_size = sizeof(ElmStringRope);
    total_size = (total_size + 7) & ~7;

    uint64_t roots[2];
    std::memcpy(&roots[0], &left,  sizeof(left));
    std::memcpy(&roots[1], &right, sizeof(right));

    void* obj = eco_alloc_with_roots(Tag_StringRope, total_size, roots, 2, 0x3);
    ElmStringRope* rope = static_cast<ElmStringRope*>(obj);
    rope->header.size = leftLen + rightLen;
    std::memcpy(&rope->left,  &roots[0], sizeof(rope->left));
    std::memcpy(&rope->right, &roots[1], sizeof(rope->right));
    rope->header.unboxed = newHeight;
    rope->hashSlot = 0;
    rope->leafCount = newLeafCount;
    return giveBuiltHash(allocator.wrap(rope), raw, kBuildRope, hashed);
}

HPointer makeUtf8View(HPointer base, u32 byteOffset, u32 len) {
    if (len == 0) return alloc::emptyString();
    auto& allocator = Allocator::instance();

    void* base_obj = Allocator::resolveFast(base);
    if (base_obj) {
        Header* h = static_cast<Header*>(base_obj);
        if (h->tag == Tag_ByteBufferSlice) {
            ElmByteBufferSlice* inner = static_cast<ElmByteBufferSlice*>(base_obj);
            base = inner->base;
            byteOffset += inner->offset;
        } else if (h->tag == Tag_StringUtf8View) {
            ElmStringUtf8View* inner = static_cast<ElmStringUtf8View*>(base_obj);
            base = inner->base;
            byteOffset += inner->offset;
        }
    }

    size_t total_size = (sizeof(ElmStringUtf8View) + 7) & ~7;
    uint64_t roots[1];
    std::memcpy(&roots[0], &base, sizeof(base));
    ElmStringUtf8View* v = static_cast<ElmStringUtf8View*>(
        eco_alloc_with_roots(Tag_StringUtf8View, total_size, roots, 1, 0x1));
    std::memcpy(&base, &roots[0], sizeof(base));
    v->header.size = len;
    std::memcpy(&v->base, &roots[0], sizeof(v->base));
    v->offset = byteOffset;
    v->hashSlot = 0;
    return allocator.wrap(v);
}

HPointer makeUtf8LeafFromBytes(const u8* bytes, u32 len, bool slot) {
    if (len == 0) return alloc::emptyString();
    auto& allocator = Allocator::instance();

    if (!allocator.getConfig().utf8_strings_enabled) {
        std::vector<u16> wide(len);
        Utf8::widenAscii(bytes, len, wide.data());
        return alloc::allocString(wide.data(), len);
    }

    // An entry is the Empty constant where there is no shared String. An entry that is one always has a hash slot, so
    // `slot` need not be looked at.
    if (len == 1 && bytes[0] < 0x80) {
        const u64 w = eco_g_ascii_unit_strings[bytes[0]];
        if (!isEmptyBits(w)) return hpFromBits(w);
    }

    const bool flagged = slot && len < kStringHashSlotMinUnits;
    size_t total_size = flatStringByteSize(len, sizeof(u8), flagged);
    if (total_size >= allocator.getLargeObjectThreshold()) {
        // There is no large UTF-8 leaf.
        std::vector<u16> wide(len);
        Utf8::widenAscii(bytes, len, wide.data());
        return alloc::allocString(wide.data(), len);
    }

    // The allocation below may move or free bytes inside the heap range, so they are copied out first. Bytes outside
    // it are read after the allocation.
    const u8* src = bytes;
    u8 small[256];
    std::vector<u8> big;
    if (allocator.isInHeap(const_cast<u8*>(bytes))) {
        if (len <= sizeof(small)) {
            std::memcpy(small, bytes, len);
            src = small;
        } else {
            big.assign(bytes, bytes + len);
            src = big.data();
        }
    }
    void* obj = eco_alloc_with_roots(Tag_StringUtf8Leaf, total_size, nullptr, 0, 0);
    ElmStringUtf8Leaf* leaf = static_cast<ElmStringUtf8Leaf*>(obj);
    leaf->header.size = len;
    if (flagged) leaf->header.refcount = kHashSlotFlag;
    initStringHashSlot(leaf);
    std::memcpy(leaf->bytes, src, len);
#if ECO_HEAP_VALIDATE
    for (u32 i = 0; i < len; ++i)
        assert(!(leaf->bytes[i] & 0x80) && "UTF-8 leaf must be all-ASCII");
#endif
    return allocator.wrap(leaf);
}

// Declared in HeapHelpers.hpp, and defined here because it needs the functions that build the UTF-8 forms.
bool tryMakeAsciiString(const char* data, size_t len, HPointer* out) {
    auto& allocator = Allocator::instance();
    if (!allocator.getConfig().utf8_strings_enabled) return false;
    if (len == 0 || len > 0xFFFFFFFFull) return false;
    const u8* bytes = reinterpret_cast<const u8*>(data);
    if (!Utf8::allAscii(bytes, len)) return false;
    size_t leafSize = flatStringByteSize(len, sizeof(u8));
    if (leafSize < allocator.getLargeObjectThreshold()) {
        *out = makeUtf8LeafFromBytes(bytes, static_cast<u32>(len));
        return true;
    }
    // `makeUtf8LeafFromBytes` would widen this many bytes to UTF-16.
    HPointer buf = alloc::allocByteBuffer(bytes, len);
    *out = makeUtf8View(buf, 0, static_cast<u32>(len));
    return true;
}

AsciiOut allocAsciiOut(size_t len) {
    // A leaf of no bytes would be only a header, and no object may be as small as that.
    assert(len > 0 && "allocAsciiOut: empty strings are the Empty constant");
    auto& allocator = Allocator::instance();
    size_t leafSize = flatStringByteSize(len, sizeof(u8));
    if (leafSize < allocator.getLargeObjectThreshold()) {
        ElmStringUtf8Leaf* leaf = static_cast<ElmStringUtf8Leaf*>(
            eco_alloc_with_roots(Tag_StringUtf8Leaf, leafSize, nullptr, 0, 0));
        leaf->header.size = static_cast<u32>(len);
        initStringHashSlot(leaf);
        return AsciiOut{allocator.wrap(leaf), leaf->bytes, static_cast<u32>(len), true};
    }
    // `allocByteBufferBlank` makes large Bytes of this many. Its size is that of a leaf without a hash slot, so within
    // a few bytes of the threshold it may still make a small ByteBuffer, which can move as a leaf can.
    alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(len);
    return AsciiOut{bb.hp, bb.bytes, static_cast<u32>(len), false};
}

HPointer finishAsciiOut(const AsciiOut& out) {
#if ECO_HEAP_VALIDATE
    for (u32 i = 0; i < out.len; ++i)
        assert(!(out.dst[i] & 0x80) && "AsciiOut result must be all-ASCII");
#endif
    if (out.isLeaf) return out.hp;
    return makeUtf8View(out.hp, 0, out.len);
}

HPointer flattenToLeaf(HPointer s) {
    if (alloc::isEmbeddedConstant(s)) return s;

    void* obj = Allocator::resolveFast(s);
    if (!obj) return alloc::emptyString();

    Header* hdr = static_cast<Header*>(obj);
    if (hdr->tag == Tag_String) return s;
    if (hdr->tag == Tag_LargeStringHeader) return s;
    if (hdr->size == 0) return alloc::emptyString();

    if (isUtf8(obj))
        GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_ENSURE_FLAT, hdr->size);
    std::u16string buf = toStdU16String(obj);
    const u32 raw = buildHashConfig().propagate ? slotRaw(obj) : 0;

    // The units are in C++ memory by now, so `s` need not be rooted.
    return giveBuiltHash(alloc::allocString(reinterpret_cast<const u16*>(buf.data()), buf.size()), raw,
                         kBuildPropagate, 0);
}

HPointer ensureFlat(HPointer s) {
    if (alloc::isEmbeddedConstant(s)) return s;
    void* obj = Allocator::resolveFast(s);
    if (!obj) return s;
    Header* hdr = static_cast<Header*>(obj);
    if (hdr->tag == Tag_String) return s;
    if (hdr->tag == Tag_LargeStringHeader) return s;
    if (hdr->tag == Tag_StringUtf8View || hdr->tag == Tag_StringUtf8Leaf) {
        return flattenToLeaf(s);
    }
    if (hdr->size <= Allocator::instance().getConfig().string_flatten_limit) {
        return flattenToLeaf(s);
    }
    return s;
}

// ============================================================================
// Slicing
// ============================================================================

/// Returns a String that holds a copy of the `n` units from unit `off` of `owner`, which must be a UTF-16 leaf or a
/// large String. `n` must be more than 0, and the units must lie inside `owner`. A GC point.
///
/// If there are at most 512, all ASCII, and UTF-8 Strings are enabled, `makeUtf8LeafFromBytes` makes it, so that an
/// ASCII piece of a UTF-16 String does not make later operations widen. The result then has a hash slot, which serves
/// a String that is hashed again and again, such as an identifier. Otherwise it is a UTF-16 String.
static HPointer tinyFromFlat(HPointer owner, size_t off, size_t n) {
    auto& allocator = Allocator::instance();
    if (n <= 512 && allocator.getConfig().utf8_strings_enabled) {
        const u16* p = flatStringChars(Allocator::resolveFast(owner)) + off;
        u16 acc = 0;
        for (size_t i = 0; i < n; ++i) acc |= p[i];
        if (acc < 0x80) {
            u8 buf[512];
            for (size_t i = 0; i < n; ++i) buf[i] = static_cast<u8>(p[i]);
            return makeUtf8LeafFromBytes(buf, static_cast<u32>(n), /*slot=*/true);
        }
    }
    // Rooting `owner` also keeps the body of a large String, which the copy below reads.
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&owner);
        out = alloc::allocStringBlank(n);
    }
    std::memcpy(out.chars, flatStringChars(Allocator::resolveFast(owner)) + off, n * sizeof(u16));
    return out.hp;
}

/// Returns the units of `str` from `start` up to `end`, as `slice` describes. The whole range gives `str` itself, and
/// an empty one the Empty constant. Any other is copied if `mode` is 1, shared if it is 2, and if it is 0 copied only
/// up to `string_tiny_slice_limit` units. A shared range of a rope is made from its children in the same mode. A GC
/// point.
static HPointer sliceMode(void* str, i64 start, i64 end, int mode) {
    if (!str) return alloc::emptyString();
    Header* hdr = static_cast<Header*>(str);
    i64 len = static_cast<i64>(hdr->size);

    if (start < 0) start = std::max(i64(0), len + start);
    if (end < 0) end = std::max(i64(0), len + end);

    start = std::max(i64(0), std::min(start, len));
    end = std::max(i64(0), std::min(end, len));

    if (start >= end) return alloc::emptyString();
    if (start == 0 && end == len) return Allocator::instance().wrap(str);

    size_t slice_len = static_cast<size_t>(end - start);
    auto& allocator = Allocator::instance();
    const bool copyRange =
        mode == 1 || (mode == 0 && slice_len <= allocator.getConfig().string_tiny_slice_limit);

    if (hdr->tag == Tag_StringUtf8View || hdr->tag == Tag_StringUtf8Leaf) {
        if (copyRange) {
            auto pr = utf8Bytes(str);
            return makeUtf8LeafFromBytes(pr.first + start,
                                         static_cast<u32>(slice_len), /*slot=*/true);
        }
        if (hdr->tag == Tag_StringUtf8Leaf) {
            HPointer baseHp = allocator.wrap(str);
            return makeUtf8View(baseHp, static_cast<u32>(start),
                                static_cast<u32>(slice_len));
        }
        ElmStringUtf8View* v = static_cast<ElmStringUtf8View*>(str);
        HPointer baseHp = v->base;
        u32 baseOffset = v->offset + static_cast<u32>(start);
        return makeUtf8View(baseHp, baseOffset, static_cast<u32>(slice_len));
    }

    if (copyRange) {
        if (hdr->tag == Tag_String || hdr->tag == Tag_LargeStringHeader)
            return tinyFromFlat(allocator.wrap(str), static_cast<size_t>(start), slice_len);
        if (hdr->tag == Tag_StringSlice) {
            ElmStringSlice* slc = static_cast<ElmStringSlice*>(str);
            u32 baseOffset = slc->offset;
            void* baseObj = Allocator::resolveFast(slc->base);
            if (!baseObj) return alloc::emptyString();
            assert((static_cast<Header*>(baseObj)->tag == Tag_String ||
                    static_cast<Header*>(baseObj)->tag == Tag_LargeStringHeader) &&
                   "Tag_StringSlice base must be a Tag_String or a Tag_LargeStringHeader");
            assert(static_cast<u64>(baseOffset) + static_cast<u64>(start) +
                       static_cast<u64>(slice_len) <=
                   static_cast<u64>(static_cast<Header*>(baseObj)->size) &&
                   "slice range exceeds underlying leaf");
            return tinyFromFlat(slc->base, static_cast<size_t>(baseOffset) + static_cast<size_t>(start),
                                slice_len);
        }
        HPointer srcHp = allocator.wrap(str);
        alloc::BlankString out;
        {
            Elm::StackRootGuard guard(&srcHp);
            out = alloc::allocStringBlank(slice_len);
        }
        size_t written = 0;
        forEachSegmentFrom(
            Allocator::resolveFast(srcHp), static_cast<size_t>(start), slice_len,
            [&](const u16* p, size_t n) {
                std::memcpy(out.chars + written, p, n * sizeof(u16));
                written += n;
            },
            [&](const u8* p, size_t n) {
                for (size_t i = 0; i < n; ++i) out.chars[written + i] = p[i];
                written += n;
            });
        return out.hp;
    }

    if (hdr->tag == Tag_String) {
        HPointer baseHp = allocator.wrap(str);
        return makeSlice(baseHp, static_cast<u32>(start), static_cast<u32>(slice_len));
    }
    if (hdr->tag == Tag_LargeStringHeader) {
        HPointer headerHp = allocator.wrap(str);
        return makeSlice(headerHp, static_cast<u32>(start), static_cast<u32>(slice_len));
    }

    if (hdr->tag == Tag_StringSlice) {
        ElmStringSlice* slc = static_cast<ElmStringSlice*>(str);
        HPointer baseHp = slc->base;
        u32 baseOffset = slc->offset + static_cast<u32>(start);
        return makeSlice(baseHp, baseOffset, static_cast<u32>(slice_len));
    }

    // A rope: slice the child that holds the range, or both. The recursion can go as deep as the rope is high, and
    // nothing limits that height. Every level holds at least one slot of the thread's root stack, and nothing here
    // checks that there is room.
    HPointer self = allocator.wrap(str);
    Elm::StackRootGuard rootSelf(&self);
    void* topObj = Allocator::resolveFast(self);
    if (!topObj) return alloc::emptyString();
    ElmStringRope* topRope = static_cast<ElmStringRope*>(topObj);
    HPointer leftHp = topRope->left;
    HPointer rightHp = topRope->right;

    void* leftObj = Allocator::resolveFast(leftHp);
    u32 leftLen = leftObj ? static_cast<Header*>(leftObj)->size : 0;

    if (static_cast<u64>(end) <= leftLen) {
        return sliceMode(leftObj, start, end, mode);
    }
    if (static_cast<u64>(start) >= leftLen) {
        void* rightObj = Allocator::resolveFast(rightHp);
        return sliceMode(rightObj, start - leftLen, end - leftLen, mode);
    }

    HPointer leftPiece = sliceMode(leftObj, start, static_cast<i64>(leftLen), mode);
    Elm::StackRootGuard rootLeft(&leftPiece);
    // The slice above may have collected, so the right child is read again from the rooted `self`.
    rightHp = static_cast<ElmStringRope*>(Allocator::resolveFast(self))->right;
    void* rightObj = Allocator::resolveFast(rightHp);
    HPointer rightPiece = sliceMode(rightObj, 0, end - static_cast<i64>(leftLen), mode);
    return makeRope(leftPiece, rightPiece);
}

HPointer slice(void* str, i64 start, i64 end) { return sliceMode(str, start, end, 0); }

HPointer sliceCopy(void* str, i64 start, i64 n) { return sliceMode(str, start, start + n, 1); }

HPointer sliceShare(void* str, i64 start, i64 n) { return sliceMode(str, start, start + n, 2); }

// ============================================================================
// Concatenation
// ============================================================================

/// Returns the Strings in `parts` joined in order, as a tree of ropes, or the Empty constant if there are none, or
/// the one String if there is only one.
///
/// The caller must keep `parts` rooted, because it is read after allocations. For n parts the tree adds at most ⌈log2
/// n⌉ levels above them, whatever their sizes. A GC point.
static HPointer buildBalancedRope(std::vector<HPointer>& parts) {
    if (parts.empty()) return alloc::emptyString();
    if (parts.size() == 1) return parts[0];

    // Each entry of `stack` is the String for a run of `parts`, and `counts` says how many parts it covers. While the
    // top entry covers at least as many as the one below it, the two are joined, as in a binary counter.
    std::vector<HPointer> stack;
    std::vector<size_t> counts;
    stack.reserve(parts.size());
    counts.reserve(parts.size());
    auto mergeTop = [&]() {
        HPointer top = stack[stack.size() - 1];
        HPointer next = stack[stack.size() - 2];
        HPointer merged;
        {
            Elm::StackRootRangeGuard stack_guard(stack.data(), stack.size(), ~0ULL);
            merged = makeRope(next, top);
        }
        size_t c = counts[counts.size() - 1] + counts[counts.size() - 2];
        stack.pop_back();
        stack.pop_back();
        counts.pop_back();
        counts.pop_back();
        stack.push_back(merged);
        counts.push_back(c);
    };
    for (auto& hp : parts) {
        stack.push_back(hp);
        counts.push_back(1);
        while (stack.size() >= 2 && counts[counts.size() - 1] >= counts[counts.size() - 2]) mergeTop();
    }
    // The counts that are left are the binary digits of n, smallest at the top, so joining from the top keeps to the
    // bound on the height.
    while (stack.size() >= 2) mergeTop();
    return stack[0];
}

/// Returns the String `leafHp` as a new UTF-8 form if it is a UTF-16 leaf, all ASCII, and UTF-8 Strings are enabled,
/// and otherwise `leafHp` itself. So a result that was built through UTF-16 only because one part was UTF-16 does not
/// make later operations widen.
///
/// Either result is given the hash state `raw`, with `site` and `hashed`, as `giveBuiltHash` describes. A GC point if
/// it makes a new String.
static HPointer healAsciiResult(HPointer leafHp, u32 raw, int site, u64 hashed) {
    auto& allocator = Allocator::instance();
    if (!allocator.getConfig().utf8_strings_enabled) return giveBuiltHash(leafHp, raw, site, hashed);
    if (alloc::isEmbeddedConstant(leafHp)) return leafHp;
    void* obj = Allocator::resolveFast(leafHp);
    if (!obj || static_cast<Header*>(obj)->tag != Tag_String) return giveBuiltHash(leafHp, raw, site, hashed);
    ElmString* s = static_cast<ElmString*>(obj);
    size_t n = s->header.size;
    u16 acc = 0;
    for (size_t i = 0; i < n; ++i) acc |= s->chars[i];
    if (acc >= 0x80 || n == 0) return giveBuiltHash(leafHp, raw, site, hashed);
    AsciiOut out;
    { Elm::StackRootGuard guard(&leafHp); out = allocAsciiOut(n); }
    ElmString* s2 = static_cast<ElmString*>(Allocator::resolveFast(leafHp));
    for (size_t i = 0; i < n; ++i) out.dst[i] = static_cast<u8>(s2->chars[i]);
    return giveBuiltHash(finishAsciiOut(out), raw, site, hashed);
}

HPointer concat(HPointer stringList) {
    auto& allocator = Allocator::instance();

    size_t total_len = 0;
    size_t count = 0;
    bool allUtf8 = true;
    for (alloc::ListCursor lc(stringList); !lc.done(); lc.next()) {
        if (!alloc::isEmptyString(lc.current().p)) {
            void* strObj = Allocator::resolveFast(lc.current().p);
            if (strObj) {
                total_len += static_cast<Header*>(strObj)->size;
                ++count;
                if (!isUtf8(strObj)) allUtf8 = false;
            }
        }
    }

    if (total_len == 0) return alloc::emptyString();

    if (total_len <= allocator.getConfig().string_flatten_limit) {
        // The result's hash state is composed first, while `stringList` is still current.
        u32 raw = 0;
        u64 hashed = 0;
        const BuildHashConfig& hc = buildHashConfig();
        ComposeCheck cc;
        if (hc.compose && total_len >= kStringHashSlotMinUnits) {
            for (alloc::ListCursor lc(stringList); !lc.done() && !cc.blocked; lc.next())
                if (!alloc::isEmptyString(lc.current().p)) cc.add(Allocator::resolveFast(lc.current().p), hc);
        }
        if (hc.compose && total_len >= kStringHashSlotMinUnits && cc.ok(hc)) {
            BuildHashing bh(hc);
            u32 r = crc32c::kEmpty;
            for (alloc::ListCursor lc(stringList); !lc.done() && r != 0; lc.next()) {
                if (alloc::isEmptyString(lc.current().p)) continue;
                void* strObj = Allocator::resolveFast(lc.current().p);
                if (strObj) r = composeRaw(r, partRaw(strObj, bh), static_cast<Header*>(strObj)->size);
            }
            raw = r;
            hashed = bh.hashed;
        }
        if (allUtf8 && allocator.getConfig().utf8_strings_enabled) {
            HPointer listHp = stringList;
            AsciiOut out;
            { Elm::StackRootGuard g(&listHp); out = allocAsciiOut(total_len); }
            size_t off = 0;
            for (alloc::ListCursor lc(listHp); !lc.done(); lc.next()) {
                if (!alloc::isEmptyString(lc.current().p)) {
                    void* strObj = Allocator::resolveFast(lc.current().p);
                    if (strObj) {
                        auto pr = utf8Bytes(strObj);
                        std::memcpy(out.dst + off, pr.first, pr.second);
                        off += pr.second;
                    }
                }
            }
            return giveBuiltHash(finishAsciiOut(out), raw, kBuildConcat, hashed);
        }

        size_t total_size = flatStringByteSize(total_len, sizeof(u16));

        uint64_t roots[1];
        std::memcpy(&roots[0], &stringList, sizeof(stringList));
        ElmString* result = static_cast<ElmString*>(
            eco_alloc_with_roots(Tag_String, total_size, roots, 1, 0x1));
        std::memcpy(&stringList, &roots[0], sizeof(stringList));
        result->header.size = static_cast<u32>(total_len);
        initStringHashSlot(result);

        size_t offset = 0;
        for (alloc::ListCursor lc(stringList); !lc.done(); lc.next()) {
            if (!alloc::isEmptyString(lc.current().p)) {
                void* strObj = Allocator::resolveFast(lc.current().p);
                if (strObj) {
                    forEachSegment(strObj, [&](const u16* p, u32 n) {
                        std::memcpy(result->chars + offset, p, n * sizeof(u16));
                        offset += n;
                    });
                }
            }
        }

        return healAsciiResult(allocator.wrap(result), raw, kBuildConcat, hashed);
    }

    std::vector<HPointer> parts;
    parts.reserve(count);
    for (alloc::ListCursor lc(stringList); !lc.done(); lc.next()) {
        if (!alloc::isEmptyString(lc.current().p)) {
            void* strObj = Allocator::resolveFast(lc.current().p);
            if (strObj && static_cast<Header*>(strObj)->size > 0) {
                parts.push_back(lc.current().p);
            }
        }
    }

    Elm::StackRootRangeGuard partsGuard(parts.data(), parts.size(), ~0ULL);
    return buildBalancedRope(parts);
}

HPointer join(void* sep, HPointer stringList) {
    auto& allocator = Allocator::instance();
    size_t sep_len = sep ? static_cast<Header*>(sep)->size : 0;

    HPointer sepHp = sep ? allocator.wrap(sep) : alloc::emptyString();

    size_t total_len = 0;
    size_t count = 0;
    bool allUtf8 = true;
    for (alloc::ListCursor lc(stringList); !lc.done(); lc.next()) {
        if (!alloc::isEmptyString(lc.current().p)) {
            void* strObj = Allocator::resolveFast(lc.current().p);
            if (strObj) {
                total_len += static_cast<Header*>(strObj)->size;
                if (!isUtf8(strObj)) allUtf8 = false;
            }
        }
        ++count;
    }

    if (count == 0) return alloc::emptyString();
    total_len += sep_len * (count - 1);
    // The elements may all be empty, and the separator empty or, with only one element, not used.
    if (total_len == 0) return alloc::emptyString();
    bool sepUtf8 = (sep_len == 0) || (sep && isUtf8(sep));

    if (total_len <= allocator.getConfig().string_flatten_limit) {
        // The result's hash state is composed first, while `sep` and `stringList` are still good.
        u32 raw = 0;
        u64 hashed = 0;
        const BuildHashConfig& hc = buildHashConfig();
        ComposeCheck cc;
        if (hc.compose && total_len >= kStringHashSlotMinUnits) {
            // The separator is added once, because its state is computed once, however often it is used.
            if (sep_len > 0) cc.add(sep, hc);
            for (alloc::ListCursor lc(stringList); !lc.done() && !cc.blocked; lc.next())
                if (!alloc::isEmptyString(lc.current().p)) cc.add(Allocator::resolveFast(lc.current().p), hc);
        }
        if (hc.compose && total_len >= kStringHashSlotMinUnits && cc.ok(hc)) {
            BuildHashing bh(hc);
            const u32 sepRaw = sep_len > 0 ? partRaw(sep, bh) : crc32c::kEmpty;
            u32 r = sepRaw != 0 ? crc32c::kEmpty : 0;
            bool firstPart = true;
            for (alloc::ListCursor lc(stringList); !lc.done() && r != 0; lc.next()) {
                if (!firstPart && sep_len > 0) r = composeRaw(r, sepRaw, sep_len);
                firstPart = false;
                if (alloc::isEmptyString(lc.current().p)) continue;
                void* strObj = Allocator::resolveFast(lc.current().p);
                if (strObj) r = composeRaw(r, partRaw(strObj, bh), static_cast<Header*>(strObj)->size);
            }
            raw = r;
            hashed = bh.hashed;
        }
        if (allUtf8 && sepUtf8 && allocator.getConfig().utf8_strings_enabled) {
            HPointer listHp = stringList;
            AsciiOut out;
            { Elm::StackRootGuard g(&listHp, &sepHp); out = allocAsciiOut(total_len); }
            size_t off = 0;
            bool first = true;
            for (alloc::ListCursor lc(listHp); !lc.done(); lc.next()) {
                if (!first && sep_len > 0) {
                    auto ps = utf8Bytes(Allocator::resolveFast(sepHp));
                    std::memcpy(out.dst + off, ps.first, ps.second);
                    off += ps.second;
                }
                first = false;
                if (!alloc::isEmptyString(lc.current().p)) {
                    void* strObj = Allocator::resolveFast(lc.current().p);
                    if (strObj) {
                        auto pr = utf8Bytes(strObj);
                        std::memcpy(out.dst + off, pr.first, pr.second);
                        off += pr.second;
                    }
                }
            }
            return giveBuiltHash(finishAsciiOut(out), raw, kBuildJoin, hashed);
        }

        size_t total_size = flatStringByteSize(total_len, sizeof(u16));

        uint64_t roots[2];
        std::memcpy(&roots[0], &stringList, sizeof(stringList));
        std::memcpy(&roots[1], &sepHp, sizeof(sepHp));
        ElmString* result = static_cast<ElmString*>(
            eco_alloc_with_roots(Tag_String, total_size, roots, 2, 0x3));
        std::memcpy(&stringList, &roots[0], sizeof(stringList));
        std::memcpy(&sepHp, &roots[1], sizeof(sepHp));
        result->header.size = static_cast<u32>(total_len);
        initStringHashSlot(result);

        size_t offset = 0;
        bool first = true;
        for (alloc::ListCursor lc(stringList); !lc.done(); lc.next()) {
            if (!first && sep_len > 0) {
                void* sepObj = Allocator::resolveFast(sepHp);
                forEachSegment(sepObj, [&](const u16* p, u32 n) {
                    std::memcpy(result->chars + offset, p, n * sizeof(u16));
                    offset += n;
                });
            }
            first = false;

            if (!alloc::isEmptyString(lc.current().p)) {
                void* strObj = Allocator::resolveFast(lc.current().p);
                if (strObj) {
                    forEachSegment(strObj, [&](const u16* p, u32 n) {
                        std::memcpy(result->chars + offset, p, n * sizeof(u16));
                        offset += n;
                    });
                }
            }
        }
        return healAsciiResult(allocator.wrap(result), raw, kBuildJoin, hashed);
    }

    std::vector<HPointer> parts;
    parts.reserve(count * 2);
    bool first = true;
    for (alloc::ListCursor lc(stringList); !lc.done(); lc.next()) {
        if (!first && sep_len > 0) {
            parts.push_back(sepHp);
        }
        first = false;
        if (!alloc::isEmptyString(lc.current().p)) {
            void* strObj = Allocator::resolveFast(lc.current().p);
            if (strObj && static_cast<Header*>(strObj)->size > 0) {
                parts.push_back(lc.current().p);
            }
        }
    }

    Elm::StackRootRangeGuard partsGuard(parts.data(), parts.size(), ~0ULL);
    return buildBalancedRope(parts);
}

// ============================================================================
// Searching
// ============================================================================

// A count, for each of the five search operations, of its calls and of how many of them had a rope as the haystack or
// the needle. It is on if the environment variable `ECO_STRING_SEARCH_CENSUS` is `1`, and if anything was counted, a
// table is printed to stderr by an `atexit` handler. The counters are plain, so while it is on, all searches must be
// on one thread at a time.
namespace search_census {

/// The search operations counted. `OpCount` is their number. The values index `counts` and `kOpNames`.
enum Op { Contains, StartsWith, EndsWith, Indexes, Split, OpCount };
/// The names of the operations in the table that is printed, in the order of `Op`.
const char* const kOpNames[OpCount] = {"contains", "startsWith", "endsWith", "indexes", "split"};

/// The counts for one operation. `ropeHaystackUnits` is the total length of the haystacks that were ropes.
struct Counts {
    uint64_t calls = 0, ropeHaystack = 0, ropeNeedle = 0, ropeHaystackUnits = 0;
};
/// The counts of each operation, indexed by `Op`.
Counts counts[OpCount];

/// Returns whether the census is on. The environment is read once, at the first call.
bool enabled() {
    static const bool on = [] {
        const char* v = std::getenv("ECO_STRING_SEARCH_CENSUS");
        return v != nullptr && std::string(v) == "1";
    }();
    return on;
}

/// Prints the table to stderr. It is the exit handler of the census.
void print() {
    std::fprintf(stderr, "\n=== String search rope census (ECO_STRING_SEARCH_CENSUS) ===\n");
    std::fprintf(stderr, "  %-11s %12s %14s %12s %16s\n", "op", "calls", "rope haystack", "rope needle",
                 "rope hay units");
    for (int i = 0; i < OpCount; ++i) {
        const Counts& c = counts[i];
        std::fprintf(stderr, "  %-11s %12llu %14llu %12llu %16llu\n", kOpNames[i],
                     static_cast<unsigned long long>(c.calls), static_cast<unsigned long long>(c.ropeHaystack),
                     static_cast<unsigned long long>(c.ropeNeedle),
                     static_cast<unsigned long long>(c.ropeHaystackUnits));
    }
}

/// Returns whether `s` is a rope, which null is not.
bool isRope(void* s) { return s && static_cast<Header*>(s)->tag == Tag_StringRope; }

/// Counts one call of `op` with the operands `needle` and `haystack`, either of which may be null. Does nothing if
/// the census is off. The first call that counts registers the exit handler.
void note(Op op, void* needle, void* haystack) {
    if (!enabled()) return;
    static bool registered = false;
    if (!registered) {
        registered = true;
        std::atexit(print);
    }
    Counts& c = counts[op];
    c.calls++;
    if (isRope(haystack)) {
        c.ropeHaystack++;
        c.ropeHaystackUnits += static_cast<Header*>(haystack)->size;
    }
    if (isRope(needle)) c.ropeNeedle++;
}

} // namespace search_census

// A search of a long rope is made faster by searching a flat copy of it: one run of units for the vector kernels, and
// pieces for `split` that are slices of one String. But making the copy reads the whole rope and takes memory. So a
// rope that has no copy yet is searched in place the first time, and `searchHaystack` copies it if it is given it
// again while `tl_lastSearched` still names it. A rope that a collection has moved since then is not recognised.
// `eco_string_flat` makes the copy and keeps it in a small cache, where a later search may find it.

/// The shortest rope, in UTF-16 units, that is copied to be searched. A shorter one is cheap to search in place.
constexpr size_t kSearchFlatMinUnits = 4096;
/// The longest rope, in UTF-16 units, that is copied to be searched. The copy of a longer one would take too much
/// memory.
constexpr size_t kSearchFlatMaxUnits = size_t{8} << 20;

/// A rope that may be copied if it is searched again: its `HPointer` as a word, and the `heapGeneration` it belongs
/// to, since a heap that has been reset uses the same addresses again.
///
/// `bits` is not a root, so it may be stale. It is only ever compared, and never resolved. A stale word that happens
/// to match another rope makes that rope be copied one search early, which does no harm.
struct LastSearched {
    u64 bits = 0;
    u64 generation = 0;
};
/// The last rope of a length that may be copied that `searchHaystack` left to be searched in place on this thread.
/// `bits` is 0 before the first one, and from the time `searchHaystack` makes a copy until it next leaves a rope so.
thread_local LastSearched tl_lastSearched;

/// Returns whether `hay` is a rope of a length that may be copied to be searched. `hay` must not be null.
static bool flatSearchCandidate(void* hay) {
    if (!isRope(hay)) return false;
    const size_t n = static_cast<Header*>(hay)->size;
    return n >= kSearchFlatMinUnits && n <= kSearchFlatMaxUnits;
}

/// Returns the flat copy of `hay` if `flatSearchCandidate(hay)` and the cache of `eco_string_flat` has one, and
/// otherwise `hay`. `hay` must not be null. The address is stale after the next GC point.
static void* cachedFlatHaystack(void* hay) {
    if (!flatSearchCandidate(hay)) return hay;
    const u64 flat = eco_string_flat_cached(hpBits(Allocator::instance().wrap(hay)));
    return flat ? Allocator::resolveFast(hpFromBits(flat)) : hay;
}

/// Returns the String to search in place of `hay`. For a rope that `flatSearchCandidate` accepts, that is its flat
/// copy, if the cache has one or `tl_lastSearched` names this rope. In any other case it is `hay`.
///
/// A GC point. `needle` is kept alive and set to its good address afterwards. Neither may be null. The returned
/// address and `needle` are good until the next GC point.
static void* searchHaystack(void* hay, void*& needle) {
    if (!flatSearchCandidate(hay)) return hay;
    auto& allocator = Allocator::instance();
    HPointer hp = allocator.wrap(hay);
    const u64 bits = hpBits(hp);
    if (const u64 flat = eco_string_flat_cached(bits)) return Allocator::resolveFast(hpFromBits(flat));
    const u64 generation = allocator.heapGeneration();
    if (tl_lastSearched.bits != bits || tl_lastSearched.generation != generation) {
        tl_lastSearched = LastSearched{bits, generation};
        return hay;
    }
    tl_lastSearched = LastSearched{};
    HPointer np = allocator.wrap(needle);
    HPointer flat;
    {
        Elm::StackRootGuard guard(&hp, &np);
        flat = eco_string_flat(HPtr::fromBits(bits)).toHPointer();
    }
    needle = Allocator::resolveFast(np);
    return Allocator::resolveFast(flat);
}

bool contains(void* needle, void* haystack) {
    search_census::note(search_census::Contains, needle, haystack);
    if (!needle) return true;
    if (!haystack) return false;

    size_t needle_len = rawLen(needle);
    size_t haystack_len = rawLen(haystack);
    if (needle_len == 0) return true;
    if (needle_len > haystack_len) return false;

    // Making a copy could collect, which `contains` must not do, so one is used only if it exists.
    haystack = cachedFlatHaystack(haystack);

    UnitRun h = unitRun(haystack);
    UnitRun n = unitRun(needle);
    if (h.ok() && n.ok()) {
        bool found = false;
        withUnitRuns(h, n, [&](auto hp, auto np) {
            forEachUnitMatch(hp, h.n, np, n.n, false, [&](size_t) { found = true; return false; });
        });
        return found;
    }

    NeedleRun nd(needle);
    bool found = false;
    forEachUnitMatchSegmented(haystack, nd.run, false, [&](size_t) { found = true; return false; });
    return found;
}

bool startsWith(void* prefix, void* str) {
    search_census::note(search_census::StartsWith, prefix, str);
    if (!prefix) return true;
    if (!str) return false;

    size_t prefix_len = rawLen(prefix);
    size_t str_len = rawLen(str);
    if (prefix_len > str_len) return false;
    if (prefix_len == 0) return true;

    str = searchHaystack(str, prefix);
    UnitRun s = unitRun(str);
    UnitRun p = unitRun(prefix);
    if (s.ok() && p.ok()) {
        return withUnitRuns(s, p, [&](auto sp, auto pp) { return unitsEqual(sp, pp, prefix_len); });
    }

    NeedleRun nd(prefix);
    return unitsEqualAt(str, 0, nd.run);
}

bool endsWith(void* suffix, void* str) {
    search_census::note(search_census::EndsWith, suffix, str);
    if (!suffix) return true;
    if (!str) return false;

    size_t suffix_len = rawLen(suffix);
    size_t str_len = rawLen(str);
    if (suffix_len > str_len) return false;
    if (suffix_len == 0) return true;

    size_t offset = str_len - suffix_len;

    str = searchHaystack(str, suffix);
    UnitRun s = unitRun(str);
    UnitRun x = unitRun(suffix);
    if (s.ok() && x.ok()) {
        return withUnitRuns(s, x, [&](auto sp, auto xp) { return unitsEqual(sp + offset, xp, suffix_len); });
    }

    NeedleRun nd(suffix);
    return unitsEqualAt(str, offset, nd.run);
}

HPointer indexes(void* needle, void* haystack) {
    search_census::note(search_census::Indexes, needle, haystack);
    if (!haystack || !needle) return alloc::listNil();
    haystack = searchHaystack(haystack, needle);

    UnitRun h = unitRun(haystack);
    UnitRun n = unitRun(needle);
    if (h.ok() && n.ok()) {
        // The first `kInline` indexes are kept on the stack, so a search that finds fewer than 4 needs no vector.
        constexpr size_t kInline = 16;
        i64 inlineIdx[kInline];
        std::vector<i64> moreIdx;
        size_t count = 0;
        withUnitRuns(h, n, [&](auto hp, auto np) {
            forEachUnitMatch(hp, h.n, np, n.n, false, [&](size_t i) {
                if (count < kInline) {
                    inlineIdx[count] = static_cast<i64>(i);
                } else {
                    if (count == kInline) moreIdx.assign(inlineIdx, inlineIdx + kInline);
                    moreIdx.push_back(static_cast<i64>(i));
                }
                ++count;
                return true;
            });
        });
        if (count > kInline) return alloc::listFromInts(moreIdx);
        // From 4 elements `listFromInts` may make a chunk chain. A shorter list is built below without the vector it
        // needs.
        if (count >= 4) return alloc::listFromInts(std::vector<i64>(inlineIdx, inlineIdx + count));
        HPointer result = alloc::listNil();
        for (size_t k = count; k > 0; --k) {
            result = alloc::cons(alloc::unboxedInt(inlineIdx[k - 1]), result, static_cast<u8>(1));
        }
        return result;
    }

    std::vector<i64> indices;
    {
        NeedleRun nd(needle);
        if (nd.run.n == 0) return alloc::listNil();
        forEachUnitMatchSegmented(haystack, nd.run, false,
                                  [&](size_t i) { indices.push_back(static_cast<i64>(i)); return true; });
    }
    return alloc::listFromInts(indices);
}

/// Appends the leaves of the rope `rope`, the Strings in it that are not ropes, to `leaves`, in order, and the index
/// in `rope` of the first unit of each to `starts`. Empty leaves are left out.
///
/// The words in `leaves` are not rooted, so the caller must root them before the next GC point.
static void collectRopeLeaves(void* rope, std::vector<HPointer>& leaves, std::vector<size_t>& starts) {
    auto& allocator = Allocator::instance();
    std::vector<void*> stack;
    stack.push_back(rope);
    size_t pos = 0;
    while (!stack.empty()) {
        void* top = stack.back();
        stack.pop_back();
        Header* h = static_cast<Header*>(top);
        if (h->tag == Tag_StringRope) {
            ElmStringRope* r = static_cast<ElmStringRope*>(top);
            void* rightObj = Allocator::resolveFast(r->right);
            void* leftObj = Allocator::resolveFast(r->left);
            if (rightObj) stack.push_back(rightObj);
            if (leftObj) stack.push_back(leftObj);
        } else if (h->size > 0) {
            leaves.push_back(allocator.wrap(top));
            starts.push_back(pos);
            pos += h->size;
        }
    }
}

HPointer split(void* sep, void* str) {
    search_census::note(search_census::Split, sep, str);
    if (!str) {
        return alloc::cons(alloc::boxed(alloc::emptyString()), alloc::listNil(), true);
    }

    size_t sep_len = sep ? static_cast<Header*>(sep)->size : 0;
    size_t str_len = static_cast<Header*>(str)->size;

    if (str_len == 0) {
        return alloc::cons(alloc::boxed(alloc::emptyString()), alloc::listNil(), true);
    }

    if (sep_len == 0 || !sep) {
        return toList(str);
    }
    str = searchHaystack(str, sep);

    // Phase 1 finds the separators. Nothing in it is a GC point, so the addresses of the units stay good.
    std::vector<size_t> splitPositions;
    UnitRun strRun = unitRun(str);
    UnitRun sepRun = unitRun(sep);
    // The leaves of a rope, with the index of the first unit of each. Phase 2 slices a part from the leaf that holds
    // it. Slicing the rope would walk down it again for every part, and the height of a rope that grew by appends is
    // near the number of its leaves.
    std::vector<HPointer> leaves;
    std::vector<size_t> leafStarts;
    if (strRun.ok() && sepRun.ok()) {
        withUnitRuns(strRun, sepRun, [&](auto hp, auto np) {
            forEachUnitMatch(hp, strRun.n, np, sepRun.n, false,
                             [&](size_t i) { splitPositions.push_back(i); return true; });
        });
    } else {
        NeedleRun nd(sep);
        forEachUnitMatchSegmented(str, nd.run, false,
                                  [&](size_t i) { splitPositions.push_back(i); return true; });
        if (static_cast<Header*>(str)->tag == Tag_StringRope) collectRopeLeaves(str, leaves, leafStarts);
    }

    // Phase 2 builds the parts. Making one is a GC point, so the source, its leaves and the parts already made are
    // rooted, and the String that a slice is taken from is resolved just before it.
    auto& allocator = Allocator::instance();
    size_t numParts = splitPositions.size() + 1;
    std::vector<HPointer> parts(numParts, alloc::listNil());
    HPointer srcHp = allocator.wrap(str);
    auto& rs = allocator.getRootSet();
    size_t saved = rs.stackRangePoint();
    // The slots of `parts` that are not filled yet hold an embedded constant, which a collection skips.
    rs.pushStackRootRange(parts.data(), parts.size(), ~0ULL);
    rs.pushStackRootRange(&srcHp, 1, ~0ULL);
    if (!leaves.empty()) rs.pushStackRootRange(leaves.data(), leaves.size(), ~0ULL);
    // Makes the part [s, e). In a rope it is a slice of the leaf that holds it, or is joined from slices of the
    // leaves it covers: with `makeRope`, which copies no units, if the part is longer than `kRopeLeafMergeMax`, and
    // otherwise with `append`. The parts are made in order, so the leaf index `li` only moves forward.
    size_t li = 0;
    auto part = [&](size_t s, size_t e) -> HPointer {
        if (!leaves.empty() && s < e) {
            while (li + 1 < leaves.size() && leafStarts[li + 1] <= s) ++li;
            void* leaf = Allocator::resolveFast(leaves[li]);
            const size_t ls = leafStarts[li];
            const size_t le = ls + static_cast<Header*>(leaf)->size;
            if (e <= le)
                return slice(leaf, static_cast<i64>(s - ls), static_cast<i64>(e - ls));
            const bool asRope = e - s > kRopeLeafMergeMax;
            HPointer acc = slice(leaf, static_cast<i64>(s - ls), static_cast<i64>(le - ls));
            Elm::StackRootGuard accRoot(&acc);
            for (size_t k = li + 1; k < leaves.size() && leafStarts[k] < e; ++k) {
                void* lk = Allocator::resolveFast(leaves[k]);
                const size_t ks = leafStarts[k];
                const size_t ke = std::min(e, ks + static_cast<size_t>(static_cast<Header*>(lk)->size));
                HPointer piece = slice(lk, 0, static_cast<i64>(ke - ks));
                acc = asRope ? makeRope(acc, piece)
                            : append(Allocator::resolveFast(acc), Allocator::resolveFast(piece));
            }
            return acc;
        }
        return slice(Allocator::resolveFast(srcHp), static_cast<i64>(s), static_cast<i64>(e));
    };
    size_t start = 0;
    for (size_t idx = 0; idx < splitPositions.size(); ++idx) {
        parts[idx] = part(start, splitPositions[idx]);
        start = splitPositions[idx] + sep_len;
    }
    parts[splitPositions.size()] = part(start, str_len);
    rs.restoreStackRangePoint(saved);
    return alloc::listFromPointers(parts);
}

HPointer toList(void* str) {
    if (!str) return alloc::listNil();
    if (isUtf8(str))
        GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_TO_LIST, static_cast<Header*>(str)->size);
    auto buf = toStdU16String(str);
    size_t len = buf.size();
    if (len == 0) return alloc::listNil();

    // The code points are counted first, because the buffer must not be reallocated once it is rooted.
    const u16* chars = reinterpret_cast<const u16*>(buf.data());
    size_t count = 0;
    for (size_t i = 0; i < len; ++count) (void)nextCodePoint(chars, len, i);
    std::vector<HPointer> charPtrs(count, alloc::listNil());
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(charPtrs.data(), charPtrs.size(), ~0ULL);

    size_t k = 0;
    for (size_t i = 0; i < len; ++k) {
        charPtrs[k] = fromChar(nextCodePoint(chars, len, i));
    }

    rs.restoreStackRangePoint(saved);
    return alloc::listFromPointers(charPtrs);
}

/// Returns the first code point of `str`, and stores in `used` how many units it takes. `str` must not be null or
/// empty.
static u32 firstCodePoint(void* str, size_t& used) {
    UnitRun r = unitRun(str);
    if (r.ok() && r.n > 0) {
        used = 1;
        if (r.bytes) return r.bytes[0];
        const u32 u = r.wide[0];
        if (isHighSurrogate(u) && r.n > 1 && isLowSurrogate(r.wide[1])) {
            used = 2;
            return combineSurrogates(u, r.wide[1]);
        }
        return u;
    }
    used = 0;
    return codePointAt(str, static_cast<Header*>(str)->size, used);
}

int32_t unconsChar(void* str) {
    if (!str) return -1;
    const u32 n = static_cast<Header*>(str)->size;
    if (n == 0) return -1;
    size_t used = 0;
    return static_cast<int32_t>(firstCodePoint(str, used));
}

HPointer unconsRest(void* str) {
    if (!str) return alloc::emptyString();
    Header* hdr = static_cast<Header*>(str);
    if (hdr->size == 0) return alloc::emptyString();
    size_t used = 0;
    (void)firstCodePoint(str, used);
    const u32 restLen = hdr->size - static_cast<u32>(used);
    if (restLen == 0) return alloc::emptyString();
    auto& allocator = Allocator::instance();
    switch (hdr->tag) {
        case Tag_String:
        case Tag_LargeStringHeader:
            return makeSlice(allocator.wrap(str), static_cast<u32>(used), restLen);
        case Tag_StringSlice: {
            ElmStringSlice* slc = static_cast<ElmStringSlice*>(str);
            return makeSlice(slc->base, slc->offset + static_cast<u32>(used), restLen);
        }
        case Tag_StringUtf8Leaf:
            return makeUtf8View(allocator.wrap(str), 1, restLen);
        case Tag_StringUtf8View: {
            ElmStringUtf8View* v = static_cast<ElmStringUtf8View*>(str);
            return makeUtf8View(v->base, v->offset + 1, restLen);
        }
        default:
            return slice(str, static_cast<i64>(used), static_cast<i64>(hdr->size));
    }
}

HPointer uncons(void* str) {
    if (!str) return alloc::nothing();
    Header* hdr = static_cast<Header*>(str);
    if (hdr->size == 0) return alloc::nothing();

    // `used` is 1 for a UTF-8 form, since it is ASCII. The UTF-8 cases below write 1 for it.
    size_t used = 0;
    u32 firstChar = firstCodePoint(str, used);
    u32 restLen = hdr->size - static_cast<u32>(used);

    if (restLen == 0) {
        HPointer tuple = alloc::tuple2(alloc::unboxedChar(firstChar), alloc::boxed(alloc::emptyString()), 0x3);
        return alloc::just(alloc::boxed(tuple), true);
    }
    auto& allocator = Allocator::instance();
    HPointer baseHp;
    u32 restOffset;
    Tag restTag;
    switch (hdr->tag) {
        case Tag_String:
        case Tag_LargeStringHeader:
            baseHp = allocator.wrap(str);
            restOffset = static_cast<u32>(used);
            restTag = Tag_StringSlice;
            break;
        case Tag_StringSlice: {
            ElmStringSlice* slc = static_cast<ElmStringSlice*>(str);
            baseHp = slc->base;
            restOffset = slc->offset + static_cast<u32>(used);
            restTag = Tag_StringSlice;
            break;
        }
        case Tag_StringUtf8Leaf:
            baseHp = allocator.wrap(str);
            restOffset = 1;
            restTag = Tag_StringUtf8View;
            break;
        case Tag_StringUtf8View: {
            ElmStringUtf8View* v = static_cast<ElmStringUtf8View*>(str);
            baseHp = v->base;
            restOffset = v->offset + 1;
            restTag = Tag_StringUtf8View;
            break;
        }
        default: {
            HPointer rest = slice(str, static_cast<i64>(used), static_cast<i64>(hdr->size));
            HPointer tuple = alloc::tuple2(alloc::unboxedChar(firstChar), alloc::boxed(rest), 0x3);
            return alloc::just(alloc::boxed(tuple), true);
        }
    }

    // The rest, the tuple and the `Just` are allocated together, so that only the base must be rooted across a
    // collection.
    static_assert(sizeof(ElmStringSlice) == sizeof(ElmStringUtf8View), "one rest size for both forms");
    constexpr size_t kRest = (sizeof(ElmStringSlice) + 7) & ~size_t{7};
    constexpr size_t kTuple = (sizeof(Tuple2) + 7) & ~size_t{7};
    const size_t kJust = wideByteSize(Tag_Custom, 1);
    const size_t total = kRest + kTuple + kJust;
    char* region = static_cast<char*>(allocator.allocateFast(total));
    if (!region) {
        Elm::StackRootGuard guard(&baseHp);
        region = static_cast<char*>(allocator.allocateRegionSlow(total));
    }

    initHeaderForTag(getHeader(region), restTag, kRest);
    if (restTag == Tag_StringSlice) {
        ElmStringSlice* slc = reinterpret_cast<ElmStringSlice*>(region);
        slc->header.size = restLen;
        slc->base = baseHp;
        slc->offset = restOffset;
        slc->hashSlot = 0;
    } else {
        ElmStringUtf8View* v = reinterpret_cast<ElmStringUtf8View*>(region);
        v->header.size = restLen;
        v->base = baseHp;
        v->offset = restOffset;
        v->hashSlot = 0;
    }

    // The slot kinds of the tuple: 3, a raw Char, for `a`, and 0, boxed, for `b`.
    Tuple2* tuple = reinterpret_cast<Tuple2*>(region + kRest);
    initHeaderForTag(getHeader(tuple), Tag_Tuple2, kTuple);
    tuple->header.unboxed = 0x3;
    tuple->a = alloc::unboxedChar(firstChar);
    tuple->b = alloc::boxed(allocator.wrap(region));

    Custom* just = reinterpret_cast<Custom*>(region + kRest + kTuple);
    initHeaderForTag(getHeader(just), Tag_Custom, kJust);
    assert(just->header.size == 1 && just->header.unboxed == extWords(1, CUSTOM_HDR_SLOTS));
    just->ctor = 0;
    just->unboxed = 0;
    just->values[0] = alloc::boxed(allocator.wrap(tuple));
    return allocator.wrap(just);
}

HPointer map(CharToCharMapper mapFunc, void* str) {
    if (!str) return alloc::emptyString();
    u32 len = rawLen(str);
    if (len == 0) return alloc::emptyString();

    // A code point may be replaced by one that takes more units or fewer, so the length is not known until the end.
    auto buf = toStdU16String(str);
    const u16* p = reinterpret_cast<const u16*>(buf.data());
    size_t n = buf.size();
    std::vector<u16> result;
    result.reserve(n);
    for (size_t i = 0; i < n;) appendCodePoint(result, mapFunc(nextCodePoint(p, n, i)));
    return alloc::allocString(result.data(), result.size());
}

HPointer filter(CharPredicate pred, void* str) {
    if (!str) return alloc::emptyString();
    u32 len = rawLen(str);
    if (len == 0) return alloc::emptyString();

    auto& allocator = Allocator::instance();
    HPointer srcHp = allocator.wrap(str);

    if (isUtf8(str) && allocator.getConfig().utf8_strings_enabled) {
        auto pr = utf8Bytes(Allocator::resolveFast(srcHp));
        u32 kept = 0;
        for (u32 i = 0; i < pr.second; ++i)
            if (pred(static_cast<u32>(pr.first[i]))) ++kept;
        if (kept == 0) return alloc::emptyString();
        if (kept == len) return allocator.wrap(Allocator::resolveFast(srcHp));
        AsciiOut out;
        { Elm::StackRootGuard guard(&srcHp); out = allocAsciiOut(kept); }
        auto pr2 = utf8Bytes(Allocator::resolveFast(srcHp));
        u32 w = 0;
        for (u32 i = 0; i < pr2.second; ++i) {
            u8 c = pr2.first[i];
            if (pred(static_cast<u32>(c))) out.dst[w++] = c;
        }
        return finishAsciiOut(out);
    }

    // The units are copied first, because a surrogate pair may lie across two segments of a rope.
    auto buf = toStdU16String(Allocator::resolveFast(srcHp));
    const u16* p = reinterpret_cast<const u16*>(buf.data());
    size_t n = buf.size();
    std::vector<u16> kept;
    kept.reserve(n);
    for (size_t i = 0; i < n;) {
        size_t start = i;
        u32 cp = nextCodePoint(p, n, i);
        if (pred(cp)) kept.insert(kept.end(), p + start, p + i);
    }

    if (kept.empty()) return alloc::emptyString();
    if (kept.size() == len && isLeaf(Allocator::resolveFast(srcHp))) {
        return allocator.wrap(Allocator::resolveFast(srcHp));
    }
    return alloc::allocString(kept.data(), kept.size());
}

Unboxable foldl(CharFolder fold, Unboxable acc, void* str) {
    if (!str) return acc;
    Unboxable result = acc;
    if (isUtf8(str)) {
        auto pr = utf8Bytes(str);
        std::string snap(reinterpret_cast<const char*>(pr.first), pr.second);
        for (unsigned char c : snap) result = fold(static_cast<u32>(c), result);
        return result;
    }
    auto buf = toStdU16String(str);
    const u16* p = reinterpret_cast<const u16*>(buf.data());
    size_t n = buf.size();
    for (size_t i = 0; i < n;) {
        result = fold(nextCodePoint(p, n, i), result);
    }
    return result;
}

Unboxable foldr(CharFolder fold, Unboxable acc, void* str) {
    if (!str) return acc;
    Unboxable result = acc;
    if (isUtf8(str)) {
        auto pr = utf8Bytes(str);
        std::string snap(reinterpret_cast<const char*>(pr.first), pr.second);
        for (size_t i = snap.size(); i > 0; --i)
            result = fold(static_cast<u32>(static_cast<unsigned char>(snap[i - 1])), result);
        return result;
    }
    auto buf = toStdU16String(str);
    const u16* p = reinterpret_cast<const u16*>(buf.data());
    for (size_t i = buf.size(); i > 0;) {
        result = fold(prevCodePoint(p, i), result);
    }
    return result;
}

std::string toStdString(void* str) {
    if (!str) return {};
    // ASCII bytes are already UTF-8.
    {
        Header* hdr = static_cast<Header*>(str);
        if (hdr->tag == Tag_StringUtf8View || hdr->tag == Tag_StringUtf8Leaf) {
            auto pr = utf8Bytes(str);
            return std::string(reinterpret_cast<const char*>(pr.first), pr.second);
        }
    }
    auto buf = toStdU16String(str);
    const u16* p = reinterpret_cast<const u16*>(buf.data());
    const size_t n = buf.size();

    // The length in UTF-8 is counted first, so that the result is allocated once.
    size_t out_bytes = 0;
    for (size_t i = 0; i < n; ++i) {
        u16 c = p[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n) {
            u16 c2 = p[i + 1];
            if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                out_bytes += 4;
                ++i;
                continue;
            }
        }
        if (c < 0x80)       out_bytes += 1;
        else if (c < 0x800) out_bytes += 2;
        else                out_bytes += 3;
    }

    std::string result(out_bytes, '\0');
    char* out = result.data();
    size_t w = 0;
    for (size_t i = 0; i < n; ++i) {
        u16 c = p[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n) {
            u16 c2 = p[i + 1];
            if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                uint32_t codepoint = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                out[w++] = static_cast<char>(0xF0 | ((codepoint >> 18) & 0x07));
                out[w++] = static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F));
                out[w++] = static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
                out[w++] = static_cast<char>(0x80 | (codepoint & 0x3F));
                ++i;
                continue;
            }
        }
        if (c < 0x80) {
            out[w++] = static_cast<char>(c);
        } else if (c < 0x800) {
            out[w++] = static_cast<char>(0xC0 | ((c >> 6) & 0x1F));
            out[w++] = static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out[w++] = static_cast<char>(0xE0 | ((c >> 12) & 0x0F));
            out[w++] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out[w++] = static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return result;
}


// ============================================================================
// The out-of-line halves of equal and compare
// ============================================================================

namespace {

/// Returns the index of the first of the `n` units at which `a` and `b` differ, or `n` if they are all the same. `TA`
/// and `TB` are each `u8`, for ASCII bytes, or `u16`.
template <class TA, class TB>
inline size_t firstDiff(const TA* a, const TB* b, size_t n) {
    if constexpr (std::is_same_v<TA, TB>) {
        if (std::memcmp(a, b, n * sizeof(TA)) == 0) return n;
    } else {
        // Blocks of 32 units are compared without a branch for each unit, which a compiler can turn into vector code.
        constexpr size_t kBlock = 32;
        size_t i = 0;
        for (; i + kBlock <= n; i += kBlock) {
            u16 diff = 0;
            for (size_t j = 0; j < kBlock; ++j)
                diff |= static_cast<u16>(static_cast<u16>(a[i + j]) ^ static_cast<u16>(b[i + j]));
            if (diff) break;
        }
        for (; i < n; ++i)
            if (static_cast<u16>(a[i]) != static_cast<u16>(b[i])) return i;
        return n;
    }
    for (size_t i = 0; i < n; ++i)
        if (static_cast<u16>(a[i]) != static_cast<u16>(b[i])) return i;
    return n;
}

/// A walk over the segments of a String that gives them one at a time, in order, so that a comparison that stops
/// early never visits the rest of a rope.
///
/// It keeps raw addresses, so a GC point ends its use, and the String must be reachable until then. Copying a cursor
/// makes an independent one at the same place.
class SegCursor {
public:
    /// Starts before the first segment of `str`. For null there are none.
    explicit SegCursor(void* str) {
        if (!str) return;
        Header* h = static_cast<Header*>(str);
        if (h->tag == Tag_StringRope && h->unboxed >= kRopeHeightMax) {
            deep_.reserve(ropeWalkReserve(str));
            useDeep_ = true;
        }
        push(str);
    }
    /// Stores the next segment that is not empty in `seg` and returns true, or returns false if there are no more, and
    /// leaves `seg` as it was. The segment stays good only as long as `SegView` says.
    bool next(SegView& seg) {
        while (void* top = pop()) {
            if (static_cast<Header*>(top)->tag == Tag_StringRope) {
                ElmStringRope* r = static_cast<ElmStringRope*>(top);
                // The right child is pushed first so that the left is visited first.
                if (void* right = Allocator::resolveFast(r->right)) push(right);
                if (void* left = Allocator::resolveFast(r->left)) push(left);
                continue;
            }
            UnitRun run = unitRun(top);
            if (run.n == 0) continue;
            seg = run.wide ? SegView{run.wide, run.n, true} : SegView{run.bytes, run.n, false};
            return true;
        }
        return false;
    }

private:
    // The stack of subtrees still to visit holds at most one more than the height of the rope. If the stored height is
    // below `kRopeHeightMax` it is the true height, and `fixed_` is large enough. Otherwise `deep_` is used instead.

    /// The capacity of `fixed_`: enough for every rope whose stored height is below `kRopeHeightMax`.
    static constexpr u32 kFixed = 64;
    void* fixed_[kFixed];   ///< The stack, if `useDeep_` is false. The addresses are not owned.
    u32 n_ = 0;             ///< The number of entries in `fixed_`.
    bool useDeep_ = false;
    std::vector<void*> deep_;   ///< The stack, if `useDeep_` is true. The addresses are not owned.

    /// Pushes the String `o`, which must not be null.
    void push(void* o) {
        if (useDeep_) {
            deep_.push_back(o);
        } else {
            assert(n_ < kFixed && "SegCursor: rope deeper than its stored height");
            fixed_[n_++] = o;
        }
    }
    /// Removes the top of the stack and returns it, or returns null if the stack is empty.
    void* pop() {
        if (useDeep_) {
            if (deep_.empty()) return nullptr;
            void* o = deep_.back();
            deep_.pop_back();
            return o;
        }
        return n_ ? fixed_[--n_] : nullptr;
    }
};

/// Returns whether `a` and `b` differ at some unit before the end of the shorter one, and if so stores the units at
/// the first such place, that of `a` in `ca` and that of `b` in `cb`. Otherwise `ca` and `cb` are left as they were.
/// Null has no units.
///
/// The segments are taken one at a time, so a difference near the start costs no walk over the rest of a rope.
bool firstMismatch(void* a, void* b, u16& ca, u16& cb) {
    SegCursor ac(a), bc(b);
    SegView sa{}, sb{};
    bool haveA = ac.next(sa), haveB = bc.next(sb);
    u32 aOff = 0, bOff = 0;
    while (haveA && haveB) {
        const u32 n = std::min(sa.len - aOff, sb.len - bOff);
        size_t d;
        if (sa.isU16) {
            const u16* pa = static_cast<const u16*>(sa.p) + aOff;
            d = sb.isU16 ? firstDiff(pa, static_cast<const u16*>(sb.p) + bOff, n)
                         : firstDiff(pa, static_cast<const u8*>(sb.p) + bOff, n);
        } else {
            const u8* pa = static_cast<const u8*>(sa.p) + aOff;
            d = sb.isU16 ? firstDiff(pa, static_cast<const u16*>(sb.p) + bOff, n)
                         : firstDiff(pa, static_cast<const u8*>(sb.p) + bOff, n);
        }
        if (d < n) {
            ca = segElemAt(sa, aOff + static_cast<u32>(d));
            cb = segElemAt(sb, bOff + static_cast<u32>(d));
            return true;
        }
        aOff += n;
        bOff += n;
        if (aOff == sa.len) { haveA = ac.next(sa); aOff = 0; }
        if (bOff == sb.len) { haveB = bc.next(sb); bOff = 0; }
    }
    return false;
}

} // namespace

bool equalSlow(void* a, void* b) {
    Header* ha = static_cast<Header*>(a);
    auto [aPtr, aLen] = singleSegmentView(a);
    auto [bPtr, bLen] = singleSegmentView(b);
    if (aPtr && bPtr) {
        return std::memcmp(aPtr, bPtr, ha->size * sizeof(u16)) == 0;
    }
    u16 ca, cb;
    return !firstMismatch(a, b, ca, cb);
}

int compareSlow(void* a, void* b) {
    Header* ha = static_cast<Header*>(a);
    Header* hb = static_cast<Header*>(b);
    u16 ca, cb;
    if (firstMismatch(a, b, ca, cb)) return static_cast<int>(ca) - static_cast<int>(cb);
    return static_cast<int>(ha->size) - static_cast<int>(hb->size);
}


// ============================================================================
// Search kernels for each level of the instruction set
// ============================================================================

#ifdef ECO_UNIT_SEARCH_DISPATCH
namespace unit_search {
namespace {

/// Expands to the attribute that lets a function use AVX2, whatever the build's target is. Such a function may be
/// called only if `supported(Tier::Avx2)`.
#define ECO_T_AVX2 __attribute__((target("avx2,bmi,bmi2,popcnt")))
/// Expands to the attribute that lets a function use AVX-512F and AVX-512BW. Such a function may be called only if
/// `supported(Tier::Avx512)`.
#define ECO_T_AVX512 __attribute__((target("avx2,bmi,bmi2,popcnt,avx512f,avx512bw")))

/// The test of one block of positions with SSE2. Its functions `cand` return what `candidates` returns for the same
/// arguments, and read the same units.
struct IsaSse2 {
    /// Tests a haystack of ASCII bytes.
    template <bool One>
    static u64 cand(const u8* h, size_t off, u16 first, u16 last) { return candidates<One>(h, off, first, last); }
    /// Tests a haystack of UTF-16 units.
    template <bool One>
    static u64 cand(const u16* h, size_t off, u16 first, u16 last) { return candidates<One>(h, off, first, last); }
};

/// The test of one block of positions with AVX2. Its functions `cand` return what `candidates` returns for the same
/// arguments, and read the same units.
struct IsaAvx2 {
    /// Tests a haystack of ASCII bytes.
    template <bool One>
    ECO_T_AVX2 static u64 cand(const u8* h, size_t off, u16 first, u16 last) {
        const __m256i f = _mm256_set1_epi8(static_cast<char>(first));
        const __m256i l = _mm256_set1_epi8(static_cast<char>(last));
        u64 m = 0;
        for (unsigned j = 0; j < 2; ++j) {
            __m256i c = _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(h + 32 * j)), f);
            if constexpr (!One)
                c = _mm256_and_si256(
                    c, _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(h + off + 32 * j)), l));
            m |= static_cast<u64>(static_cast<u32>(_mm256_movemask_epi8(c))) << (32 * j);
        }
        return m;
    }
    /// Tests a haystack of UTF-16 units.
    template <bool One>
    ECO_T_AVX2 static u64 cand(const u16* h, size_t off, u16 first, u16 last) {
        const __m256i f = _mm256_set1_epi16(static_cast<short>(first));
        const __m256i l = _mm256_set1_epi16(static_cast<short>(last));
        u64 m = 0;
        for (unsigned j = 0; j < 2; ++j) {
            // No lambda for the loads: a lambda would not inherit the target attribute.
            const u16* p = h + 32 * j;
            __m256i c0 = _mm256_cmpeq_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)), f);
            __m256i c1 = _mm256_cmpeq_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + 16)), f);
            if constexpr (!One) {
                c0 = _mm256_and_si256(
                    c0, _mm256_cmpeq_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + off)), l));
                c1 = _mm256_and_si256(
                    c1, _mm256_cmpeq_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + off + 16)), l));
            }
            // packs interleaves 128-bit lanes; the permute puts positions back in order.
            const __m256i pk = _mm256_permute4x64_epi64(_mm256_packs_epi16(c0, c1), 0xD8);
            m |= static_cast<u64>(static_cast<u32>(_mm256_movemask_epi8(pk))) << (32 * j);
        }
        return m;
    }
};

/// The test of one block of positions with AVX-512. Its functions `cand` return what `candidates` returns for the
/// same arguments, and read the same units.
struct IsaAvx512 {
    /// Tests a haystack of ASCII bytes.
    template <bool One>
    ECO_T_AVX512 static u64 cand(const u8* h, size_t off, u16 first, u16 last) {
        __mmask64 k = _mm512_cmpeq_epi8_mask(_mm512_loadu_si512(h), _mm512_set1_epi8(static_cast<char>(first)));
        if constexpr (!One)
            k = _mm512_mask_cmpeq_epi8_mask(k, _mm512_loadu_si512(h + off), _mm512_set1_epi8(static_cast<char>(last)));
        return static_cast<u64>(k);
    }
    /// Tests a haystack of UTF-16 units.
    template <bool One>
    ECO_T_AVX512 static u64 cand(const u16* h, size_t off, u16 first, u16 last) {
        const __m512i f = _mm512_set1_epi16(static_cast<short>(first));
        __mmask32 a = _mm512_cmpeq_epi16_mask(_mm512_loadu_si512(h), f);
        __mmask32 b = _mm512_cmpeq_epi16_mask(_mm512_loadu_si512(h + 32), f);
        if constexpr (!One) {
            const __m512i l = _mm512_set1_epi16(static_cast<short>(last));
            a = _mm512_mask_cmpeq_epi16_mask(a, _mm512_loadu_si512(h + off), l);
            b = _mm512_mask_cmpeq_epi16_mask(b, _mm512_loadu_si512(h + off + 32), l);
        }
        return static_cast<u64>(a) | (static_cast<u64>(b) << 32);
    }
};

static_assert(kBlock == 64 && kBits == 1, "the x86 kernels test 64 positions a block, one bit each");

/// Does the work of a `ScanBytes` or a `ScanWide`, as `Hu` is `u8` or `u16`, testing each block with
/// `Isa::cand<One>`. It is always inlined, so that it is compiled for the instruction set of the kernel that calls
/// it.
template <class Isa, bool One, class Hu>
[[gnu::always_inline]] inline size_t scanBody(const Hu* h, size_t i, size_t lastStart, size_t off, u16 first, u16 last,
                                              u64* mask) {
    while (i + kBlock - 1 <= lastStart) {
        const u64 m = Isa::template cand<One>(h + i, off, first, last);
        if (m != 0) {
            *mask = m;
            return i;
        }
        i += kBlock;
    }
    *mask = 0;
    return i;
}

/// Defines the kernel `NAME`, a function of type `ScanBytes` or `ScanWide` as `HU` is `u8` or `u16`, with the
/// attribute `ATTR` and the block test `ISA`. `ONE` says whether it is for a needle of one unit. It is a macro
/// because the attribute must be written on each function.
///
/// In the names below, `B` is for bytes and `W` for UTF-16 units, and 1 is for a needle of one unit and 0 for a
/// longer one.
#define ECO_SCAN(NAME, ATTR, ISA, ONE, HU)                                                                     \
    ATTR size_t NAME(const HU* h, size_t i, size_t lastStart, size_t off, u16 first, u16 last, u64* m) {        \
        return scanBody<ISA, ONE, HU>(h, i, lastStart, off, first, last, m);                                    \
    }
ECO_SCAN(sse2B0, , IsaSse2, false, u8)
ECO_SCAN(sse2B1, , IsaSse2, true, u8)
ECO_SCAN(sse2W0, , IsaSse2, false, u16)
ECO_SCAN(sse2W1, , IsaSse2, true, u16)
ECO_SCAN(avx2B0, ECO_T_AVX2, IsaAvx2, false, u8)
ECO_SCAN(avx2B1, ECO_T_AVX2, IsaAvx2, true, u8)
ECO_SCAN(avx2W0, ECO_T_AVX2, IsaAvx2, false, u16)
ECO_SCAN(avx2W1, ECO_T_AVX2, IsaAvx2, true, u16)
ECO_SCAN(avx512B0, ECO_T_AVX512, IsaAvx512, false, u8)
ECO_SCAN(avx512B1, ECO_T_AVX512, IsaAvx512, true, u8)
ECO_SCAN(avx512W0, ECO_T_AVX512, IsaAvx512, false, u16)
ECO_SCAN(avx512W1, ECO_T_AVX512, IsaAvx512, true, u16)
#undef ECO_SCAN

/// The kernels that use SSE2, which every x86-64 CPU has.
const Kernels kSse2{{sse2B0, sse2B1}, {sse2W0, sse2W1}};
/// The kernels that use AVX2.
const Kernels kAvx2{{avx2B0, avx2B1}, {avx2W0, avx2W1}};
/// The kernels that use AVX-512.
const Kernels kAvx512{{avx512B0, avx512B1}, {avx512W0, avx512W1}};

/// Returns whether the CPU has the instructions of level `t`, as CPUID reports them, and the operating system saves
/// the registers they use, as the register XCR0 reports.
bool supported(Tier t) {
    if (t == Tier::Sse2) return true;
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & (1u << 27))) return false;  // OSXSAVE
    unsigned xlo = 0, xhi = 0;
    __asm__ volatile("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0));
    if ((xlo & 0x6) != 0x6) return false;  // XMM and YMM state
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d)) return false;
    const bool avx2 = (b & (1u << 5)) && (b & (1u << 3)) && (b & (1u << 8));  // AVX2, BMI1, BMI2
    if (t == Tier::Avx2) return avx2;
    const bool avx512 = avx2 && (b & (1u << 16)) && (b & (1u << 30));  // AVX512F, AVX512BW
    return avx512 && (xlo & 0xE6) == 0xE6;  // and the opmask and ZMM state
}

/// Returns the kernels of level `t`, a constant that is valid until the process ends.
const Kernels& kernelsOf(Tier t) { return t == Tier::Avx512 ? kAvx512 : t == Tier::Avx2 ? kAvx2 : kSse2; }

/// Returns the level to use at first, as `kernels` describes: from `ECO_UNIT_SEARCH` if it names a supported level,
/// and otherwise the highest that is supported.
Tier detect() {
    if (const char* e = std::getenv("ECO_UNIT_SEARCH")) {
        const std::string v(e);
        if (v == "sse2") return Tier::Sse2;
        if (v == "avx2" && supported(Tier::Avx2)) return Tier::Avx2;
        if (v == "avx512" && supported(Tier::Avx512)) return Tier::Avx512;
    }
    if (supported(Tier::Avx512)) return Tier::Avx512;
    if (supported(Tier::Avx2)) return Tier::Avx2;
    return Tier::Sse2;
}

/// Returns the level in use, detected at the first call. The reference is valid until the process ends, and
/// `forceTierForTesting` writes through it.
Tier& chosen() {
    static Tier t = detect();
    return t;
}

}  // namespace

const Kernels& kernels() { return kernelsOf(chosen()); }
Tier currentTier() { return chosen(); }
bool tierSupported(Tier t) { return supported(t); }
void forceTierForTesting(Tier t) { chosen() = t; }

}  // namespace unit_search
#endif

} // namespace StringOps
} // namespace Elm
