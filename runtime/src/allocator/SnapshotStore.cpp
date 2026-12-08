//===- SnapshotStore.cpp - Writing heap-layout objects into a snapshot -----===//
//
// See SnapshotStore.hpp. Each node is laid out as the HeapHelpers.hpp function of the same purpose lays it out on
// the heap; the comments name it.
//
//===----------------------------------------------------------------------===//

#include "SnapshotStore.hpp"
#include "BoxPolicy.hpp"

#include "Allocator.hpp"
#include "RuntimeExports.h"
#include "ElmCoreContainers.hpp"
#include "ExternalBody.hpp"
#include "HeapHelpers.hpp"

#include <algorithm>

namespace Elm {
namespace snapshot {

SnapshotStore::SnapshotStore() : snap_(new Snapshot()), writer_(new Writer(snap_)) { snap_->graph = tg::graph(); }

SnapshotStore::~SnapshotStore() {
    delete writer_;
    if (snap_) unref(snap_);
}

SnapshotStore::SnapshotStore(SnapshotStore&& o) noexcept
    : snap_(o.snap_), writer_(o.writer_), failed_(o.failed_), copied_(std::move(o.copied_)) {
    o.snap_ = nullptr;
    o.writer_ = nullptr;
}

Snapshot* SnapshotStore::release() {
    Snapshot* s = snap_;
    snap_ = nullptr;
    return s;
}

void* SnapshotStore::alloc(size_t bytes) {
    if (failed_) return nullptr;
    void* p = writer_->allocate(bytes);
    if (p == nullptr) failed_ = true;
    return p;
}

void* SnapshotStore::bodyMemory(size_t bytes) {
    if (failed_) return nullptr;
    // A body of kOwnChunkMin or more gets a chunk of its own, which materialize hands over instead of copying.
    void* p = bytes >= SnapshotSpace::kOwnChunkMin ? ownBody(snap_, bytes) : writer_->allocate(bytes);
    if (p == nullptr) failed_ = true;
    return p;
}

// A zeroed object of `size` bytes with its tag and (default) size field written, recorded in the snapshot.
template <class T>
T* SnapshotStore::object(Tag tag, size_t size) {
    size = (size + 7) & ~size_t(7);
    void* p = alloc(size);
    if (p == nullptr) return nullptr;
    std::memset(p, 0, size);
    Header* h = static_cast<Header*>(p);
    h->tag = tag;
    h->size = static_cast<u32>(size);   // initHeaderForTag's default; the callers set the counted ones
    appendObject(snap_, p);
    return static_cast<T*>(p);
}

// `cons`: header.size 0, the head's kind in header.unboxed.
HPointer SnapshotStore::list(const Stack& s, size_t base, size_t n) {
    HPointer tail = alloc::listNil();
    for (size_t i = n; i > 0; --i) {
        Cons* c = object<Cons>(Tag_Cons, sizeof(Cons));
        if (!c) return hpFromBits(0);
        c->header.size = 0;
        c->header.unboxed = s.kind(base + i - 1) & 0x3;
        c->head = s.get(base + i - 1);
        c->tail = tail;
        tail = word(c);
    }
    return tail;
}

// `tuple2`/`tuple3`: the kinds, 2 bits each, in header.unboxed.
HPointer SnapshotStore::tuple(const Stack& s, size_t base, size_t n) {
    u32 mask = 0;
    for (size_t i = 0; i < n; ++i) mask |= static_cast<u32>(s.kind(base + i)) << (2 * i);
    if (n == 2) {
        Tuple2* t = object<Tuple2>(Tag_Tuple2, sizeof(Tuple2));
        if (!t) return hpFromBits(0);
        t->header.unboxed = mask & 0xF;
        t->a = s.get(base);
        t->b = s.get(base + 1);
        return word(t);
    }
    Tuple3* t = object<Tuple3>(Tag_Tuple3, sizeof(Tuple3));
    if (!t) return hpFromBits(0);
    t->header.unboxed = mask & 0x3F;
    t->a = s.get(base);
    t->b = s.get(base + 1);
    t->c = s.get(base + 2);
    return word(t);
}

// `allocWideContainer`: header.size the field count, header.unboxed the extension kind words K (HEAP_019); the
// first kinds in the object's bitmap, the rest in the K words after the values.
HPointer SnapshotStore::wide(Tag tag, u16 ctor, const Stack& s, size_t base, size_t n) {
    const bool isC = tag == Tag_Custom;
    if (n > (isC ? CUSTOM_MAX_FIELDS : RECORD_MAX_FIELDS)) ecoFatalWideObject(isC ? "builder custom" : "builder record", static_cast<u32>(n));
    const u32 cap = isC ? CUSTOM_HDR_SLOTS : RECORD_HDR_SLOTS;
    const size_t size = wideByteSize(tag, static_cast<u32>(n));
    void* p = isC ? static_cast<void*>(object<Custom>(tag, size)) : static_cast<void*>(object<Record>(tag, size));
    if (!p) return hpFromBits(0);
    Header* h = static_cast<Header*>(p);
    h->size = static_cast<u32>(n);
    h->unboxed = extWords(static_cast<u32>(n), cap);
    u64 bits = 0;
    for (size_t i = 0; i < n && i < cap; ++i) bits |= u64(s.kind(base + i) & 3u) << (2 * i);
    Unboxable* values;
    if (isC) {
        Custom* c = static_cast<Custom*>(p);
        c->ctor = ctor;
        c->unboxed = bits;
        values = c->values;
    } else {
        Record* r = static_cast<Record*>(p);
        r->unboxed = bits;
        values = r->values;
    }
    for (size_t i = 0; i < n; ++i) values[i] = s.get(base + i);
    if (n > cap) {
        u64* ext = reinterpret_cast<u64*>(&values[n]);
        for (size_t i = cap; i < n; ++i) {
            const size_t r = i - cap;
            ext[r / SLOTS_PER_EXT_WORD] |= u64(s.kind(base + i) & 3u) << (2 * (r % SLOTS_PER_EXT_WORD));
        }
    }
    return word(p);
}

HPointer SnapshotStore::record(const Stack& s, size_t base, size_t n) {
    if (n == 0) return alloc::emptyRecord();
    return wide(Tag_Record, 0, s, base, n);
}

HPointer SnapshotStore::custom(u16 ctor, const Stack& s, size_t base, size_t n) {
    if (n == 0) return hpFromBits(nullConsWordFor(ctor));   // HEAP_044
    return wide(Tag_Custom, ctor, s, base, n);
}

HPointer SnapshotStore::custom1(u16 ctor, Unboxable v, u8 kind) {
    PlainElems one(1);
    one.push(v, kind);
    return wide(Tag_Custom, ctor, one, 0, 1);
}

// `allocArray`: header.size the capacity, the one element kind in header.unboxed.
HPointer SnapshotStore::jsArray(const Stack& s, size_t base, size_t n) {
    ElmArray* a = object<ElmArray>(Tag_Array, sizeof(ElmArray) + n * sizeof(Unboxable));
    if (!a) return hpFromBits(0);
    a->header.size = static_cast<u32>(n);
    a->header.unboxed = n ? (s.kind(base) & 0x3) : 0;
    a->length = static_cast<u32>(n);
    for (size_t i = 0; i < n; ++i) a->elements[i] = s.get(base + i);
    return word(a);
}

// `buildElmArray`, node for node.
HPointer SnapshotStore::array(const Stack& s, size_t base, size_t n, u8 kind) {
    constexpr size_t kBranch = 32;
    const size_t tailLen = n % kBranch;
    const size_t tailStart = n - tailLen;
    const size_t numLeaves = tailStart / kBranch;
    auto jsOf = [&](size_t from, size_t count) {
        ElmArray* a = object<ElmArray>(Tag_Array, sizeof(ElmArray) + count * sizeof(Unboxable));
        if (!a) return hpFromBits(0);
        a->header.size = static_cast<u32>(count);
        a->header.unboxed = kind & 0x3;
        a->length = static_cast<u32>(count);
        for (size_t i = 0; i < count; ++i) a->elements[i] = s.get(base + from + i);
        return word(a);
    };
    PlainElems nodes;
    auto boxed = [](HPointer p) {
        Unboxable u;
        u.p = p;
        return u;
    };
    nodes.push(boxed(jsOf(tailStart, tailLen)), 0);
    size_t levelStart = nodes.size();
    for (size_t k = 0; k < numLeaves; ++k) nodes.push(boxed(custom1(/*Leaf*/ 1, boxed(jsOf(k * kBranch, kBranch)), 0)), 0);
    size_t levelEnd = nodes.size();
    while (levelEnd - levelStart > kBranch) {
        const size_t below = levelEnd - levelStart;
        const size_t groups = (below + kBranch - 1) / kBranch;
        for (size_t g = 0; g < groups; ++g) {
            const size_t start = levelStart + g * kBranch;
            const size_t count = std::min(kBranch, levelEnd - start);
            nodes.push(boxed(custom1(/*SubTree*/ 0, boxed(jsArray(nodes, start, count)), 0)), 0);
        }
        levelStart = levelEnd;
        levelEnd = nodes.size();
    }
    HPointer tree = jsArray(nodes, levelStart, levelEnd - levelStart);
    size_t startShift = 5;
    if (numLeaves > 0) {
        size_t v = numLeaves * kBranch - 1;
        size_t depth = 0;
        while (v >= kBranch) {
            v /= kBranch;
            ++depth;
        }
        startShift = std::max<size_t>(5, 5 * depth);
    }
    PlainElems fields(4);
    fields.push(alloc::unboxedInt(static_cast<i64>(n)), 1);
    fields.push(alloc::unboxedInt(static_cast<i64>(startShift)), 1);
    fields.push(boxed(tree), 0);
    fields.push(nodes.get(0), 0);
    return custom(/*Array_elm_builtin*/ 0, fields, 0, 4);
}

// `dictFromSorted`, node for node.
void SnapshotStore::dictBuild(const Stack& kv, size_t lo, size_t hi, unsigned depth, unsigned redDepth,
                              std::vector<HPointer>& out) {
    if (lo >= hi) {
        out.push_back(alloc::dictEmpty());
        return;
    }
    const size_t mid = lo + (hi - lo) / 2;
    dictBuild(kv, lo, mid, depth + 1, redDepth, out);
    dictBuild(kv, mid + 1, hi, depth + 1, redDepth, out);
    HPointer right = out.back();
    out.pop_back();
    HPointer left = out.back();
    out.pop_back();
    PlainElems f(5);
    f.push(alloc::dictColour(depth == redDepth), 0);
    f.push(kv.get(2 * mid), kv.kind(2 * mid));
    f.push(kv.get(2 * mid + 1), kv.kind(2 * mid + 1));
    Unboxable l, r;
    l.p = left;
    r.p = right;
    f.push(l, 0);
    f.push(r, 0);
    out.push_back(custom(alloc::kDictNodeCtor, f, 0, 5));
}

HPointer SnapshotStore::dict(const Stack& kv, size_t n) {
    if (n == 0) return alloc::dictEmpty();
    unsigned maxDepth = 0;
    while ((size_t{2} << maxDepth) <= n) ++maxDepth;
    const bool perfect = ((size_t{2} << maxDepth) - 1) == n;
    const unsigned redDepth = (perfect || maxDepth == 0) ? ~0u : maxDepth;
    std::vector<HPointer> out;
    dictBuild(kv, 0, n, 0, redDepth, out);
    return out.back();
}

// `allocString`: a flat UTF-16 String with header.size its length and a zeroed hash slot, or, from the large-object
// threshold, a large String's header and body.
HPointer SnapshotStore::stringUtf16(const u16* units, size_t n) {
    if (n == 0) return alloc::emptyString();
    const size_t total = flatStringByteSize(n, sizeof(u16));
    if (total >= Allocator::instance().getLargeObjectThreshold()) {
        LargeStringHeader* h = object<LargeStringHeader>(Tag_LargeStringHeader, sizeof(LargeStringHeader));
        if (!h) return hpFromBits(0);
        void* body = bodyMemory((n * sizeof(u16) + 7) & ~size_t(7));
        if (!body) return hpFromBits(0);
        std::memcpy(body, units, n * sizeof(u16));
        h->header.size = static_cast<u32>(n);
        h->body = word(body);
        h->hashSlot = 0;
        return word(h);
    }
    ElmString* str = object<ElmString>(Tag_String, total);
    if (!str) return hpFromBits(0);
    str->header.size = static_cast<u32>(n);
    initStringHashSlot(str);
    std::memcpy(str->chars, units, n * sizeof(u16));
    return word(str);
}

HPointer SnapshotStore::stringUtf8(const char* utf8, size_t n) {
    std::u16string units;
    units.reserve(n);
    const unsigned char* b = reinterpret_cast<const unsigned char*>(utf8);
    size_t i = 0;
    while (i < n) {
        uint32_t cp = b[i];
        size_t len = 1;
        if (cp < 0x80) {
            len = 1;
        } else if ((cp & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((cp & 0x1F) << 6) | (b[i + 1] & 0x3F);
            len = 2;
        } else if ((cp & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((cp & 0x0F) << 12) | ((b[i + 1] & 0x3F) << 6) | (b[i + 2] & 0x3F);
            len = 3;
        } else if ((cp & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((cp & 0x07) << 18) | ((b[i + 1] & 0x3F) << 12) | ((b[i + 2] & 0x3F) << 6) | (b[i + 3] & 0x3F);
            len = 4;
        } else {
            cp = 0xFFFD;
        }
        i += len;
        if (cp >= 0x10000) {
            units.push_back(static_cast<char16_t>(0xD800 + ((cp - 0x10000) >> 10)));
            units.push_back(static_cast<char16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF)));
        } else {
            units.push_back(static_cast<char16_t>(cp));
        }
    }
    return stringUtf16(reinterpret_cast<const u16*>(units.data()), units.size());
}

// `allocByteBuffer`: header.size the byte count, or from the large-object threshold a large Bytes's header and body.
HPointer SnapshotStore::bytes(size_t n, u8** out) {
    *out = nullptr;
    if (n == 0) return alloc::emptyBytes();
    const size_t total = (sizeof(ByteBuffer) + n + 7) & ~size_t(7);
    if (total >= Allocator::instance().getLargeObjectThreshold()) {
        LargeByteHeader* h = object<LargeByteHeader>(Tag_LargeByteHeader, sizeof(LargeByteHeader));
        if (!h) return hpFromBits(0);
        void* body = bodyMemory((n + 7) & ~size_t(7));
        if (!body) return hpFromBits(0);
        h->header.size = static_cast<u32>(n);
        h->body = word(body);
        *out = static_cast<u8*>(body);
        return word(h);
    }
    ByteBuffer* buf = object<ByteBuffer>(Tag_ByteBuffer, total);
    if (!buf) return hpFromBits(0);
    buf->header.size = static_cast<u32>(n);
    *out = buf->bytes;
    return word(buf);
}

HPointer SnapshotStore::lent(bool isString, ext::Buffer* buf, size_t n) {
    const size_t total = isString ? flatStringByteSize(n, sizeof(u16)) : (sizeof(ByteBuffer) + n + 7) & ~size_t(7);
    if (n == 0 || total < Allocator::instance().getLargeObjectThreshold()) {
        // Small: copied, and the lend is over.
        HPointer v;
        if (isString) {
            v = stringUtf16(static_cast<const u16*>(buf->data), n);
        } else {
            u8* to = nullptr;
            v = bytes(n, &to);
            if (to) std::memcpy(to, buf->data, n);
        }
        if (failed_) ext::disarm(buf);
        ext::unref(buf);
        return v;
    }
    void* obj = isString ? static_cast<void*>(object<LargeStringHeader>(Tag_LargeStringHeader, sizeof(LargeStringHeader)))
                         : static_cast<void*>(object<LargeByteHeader>(Tag_LargeByteHeader, sizeof(LargeByteHeader)));
    ExternalBodyEntry* e = obj == nullptr ? nullptr : externalEntry(snap_, *writer_, buf, buf->data);
    if (e == nullptr) {
        failed_ = true;
        ext::disarm(buf);
        ext::unref(buf);
        return hpFromBits(0);
    }
    Header* h = static_cast<Header*>(obj);
    h->size = static_cast<u32>(n);
    h->refcount |= kLargeExternalFlag;
    const HPointer bodyHp = word(e);
    if (isString) {
        reinterpret_cast<LargeStringHeader*>(h)->body = bodyHp;
    } else {
        reinterpret_cast<LargeByteHeader*>(h)->body = bodyHp;
    }
    return word(h);
}

HPointer SnapshotStore::shrinkBytes(HPointer b, size_t n) {
    if (n == 0) return alloc::emptyBytes();
    void* p = hpToAddr(b);
    if (p) static_cast<Header*>(p)->size = static_cast<u32>(n);
    return b;
}

HPointer SnapshotStore::box(Unboxable v, u8 kind) {
    if ((kind & 3) != 0) ECO_ASSERT_NO_PRIMITIVE_BOX((kind & 3) == 1 ? Tag_Int : (kind & 3) == 2 ? Tag_Float : Tag_Char);
    // The box census counts snapshot boxes made on the eco thread only: its counters are the mutator's (HEAP_007).
    if ((kind & 3) != 0 && __builtin_expect(eco_box_census_on, 0) &&
        Allocator::instance().getCurrentThreadHeap() != nullptr)
        eco_box_census_note((kind & 3) == 1 ? Tag_Int : (kind & 3) == 2 ? Tag_Float : Tag_Char);
    switch (kind & 3) {
        case 1: {
            ElmInt* o = object<ElmInt>(Tag_Int, sizeof(ElmInt));
            if (!o) return hpFromBits(0);
            o->value = v.i;
            return word(o);
        }
        case 2: {
            ElmFloat* o = object<ElmFloat>(Tag_Float, sizeof(ElmFloat));
            if (!o) return hpFromBits(0);
            o->value = v.f;
            return word(o);
        }
        case 3: {
            ElmChar* o = object<ElmChar>(Tag_Char, sizeof(ElmChar));
            if (!o) return hpFromBits(0);
            o->value = static_cast<u32>(v.c);
            return word(o);
        }
        default: return v.p;
    }
}

// `dyn::makeDynamicSlot`: slot 0 the type id (Int), slot 1 the payload in its own kind (a raw Int, Float or Char
// kept raw, HEAP_092).
HPointer SnapshotStore::dynamic(uint32_t typeId, Unboxable v, u8 kind) {
    PlainElems f(2);
    f.push(alloc::unboxedInt(static_cast<i64>(typeId)), 1);
    f.push(v, kind);
    return custom(CTOR_DYNAMIC, f, 0, 2);
}

bool SnapshotStore::copyValue(tg::Slot s, uint64_t* out, std::string* error) {
    if (failed_) {
        if (error) *error = "snapshot space is exhausted";
        return false;
    }
    if (!copyInto(snap_, *writer_, s, copied_, /*reserveFirst=*/false, out, error)) {
        failed_ = error && error->find("exhausted") != std::string::npos;
        return false;
    }
    return true;
}

}  // namespace snapshot
}  // namespace Elm
