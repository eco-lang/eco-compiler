// The builder keeps two sequences: the finished parts, in one stack that the store supplies, and the open containers,
// as frames on the C++ heap. A frame records where its parts start in the stack. `end` makes the container's value from
// the parts above that point, drops them and the frame, and adds the value as a part of the container below. A record
// differs: its slots are placed in the stack when it is begun, and its fields fill them in any order.
//
// A word that a store function returns is not rooted, so it goes onto the stack, or straight into the next store
// function, before anything else that may collect. The functions of the builder are templates over the store, and the
// end of this file instantiates them.

#include "DynamicBuilder.hpp"
#include "DirectStore.hpp"
#include "Allocator.hpp"
#include "DynamicHeap.hpp"
#include "ExternalBody.hpp"
#include "ElmCoreContainers.hpp"
#include "HeapHelpers.hpp"
#include "JsonValue.hpp"
#include "SnapshotStore.hpp"
#include "StringOps.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Elm {
namespace dyn {

namespace {

/// Returns the slot value that holds the word `p`, for a slot of kind 0.
Unboxable boxedU(HPointer p) {
    Unboxable u;
    u.p = p;
    return u;
}

/// Returns whether the values of type `t` are stored as the one field of its one constructor. A Set is not counted,
/// though its type may be erased.
bool isErased(uint32_t t) {
    return tg::valid(t) && tg::info(t).kind == EcoTypeKind::Wrapper && tg::builtinOf(t) != EcoBuiltin::Set;
}

/// Returns the type that the values of type `t` are stored as: `t` itself, or, if it is erased
/// (`EcoTypeKind::Wrapper`), the type of its one field, looked at in the same way. A Set is returned as it is, though
/// its type may be erased. At most 64 erased types are removed.
uint32_t peel(uint32_t t) {
    for (int depth = 0; depth < 64 && isErased(t); ++depth) {
        const EcoCtorInfo* c = tg::ctorAt(tg::info(t), 0);
        if (!c || tg::ctorFieldCount(c) != 1) return t;
        t = tg::ctorFieldType(c, 0);
    }
    return t;
}

/// Returns whether `t` is `kJsonAny` or the type of a `Json.Value`.
bool isJsonType(uint32_t t) { return t == kJsonAny || (tg::valid(t) && tg::builtinOf(t) == EcoBuiltin::JsonValue); }

/// Returns type `t` as an error message names it.
std::string typeText(uint32_t t) {
    if (t == kJsonAny) return "a JSON value";
    std::string out;
    if (tg::valid(t)) tg::appendTypeName(t, out);
    return out.empty() ? "a value" : out;
}

/// Returns whether the String `w`, which must be current, is an array index as JavaScript orders the keys of an object:
/// a decimal number below 2^32 - 1 without leading zeros. If so, sets `*index` to it.
bool arrayIndexKey(uint64_t w, uint32_t* index) {
    if (isConstantBits(w)) return false;
    std::string s;
    StringOps::forEachSegment(Allocator::resolveFast(hpFromBits(w)), [&](const u16* p, u32 n) {
        for (u32 i = 0; i < n; ++i) s.push_back(p[i] < 128 ? static_cast<char>(p[i]) : 'x');
    });
    if (s.empty() || s.size() > 10 || (s.size() > 1 && s[0] == '0')) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    if (v >= 0xFFFFFFFFull) return false;
    *index = static_cast<uint32_t>(v);
    return true;
}

/// Returns whether the Strings `a` and `b`, which must be current, hold the same text.
bool sameString(uint64_t a, uint64_t b) {
    const bool ea = isConstantBits(a), eb = isConstantBits(b);
    if (ea || eb) return ea && eb;
    return StringOps::compare(Allocator::resolveFast(hpFromBits(a)), Allocator::resolveFast(hpFromBits(b))) == 0;
}

}  // namespace

// ---- The heap store ----

HPointer HeapStore::list(const Stack& s, size_t base, size_t n) {
    alloc::RootedElems sub(n);
    for (size_t i = 0; i < n; ++i) sub.push(s.get(base + i), s.kind(base + i));
    return alloc::listFromUnboxables(sub);
}

HPointer HeapStore::array(const Stack& s, size_t base, size_t n, u8 kind) {
    alloc::RootedElems sub(n);
    for (size_t i = 0; i < n; ++i) sub.push(s.get(base + i), s.kind(base + i));
    return alloc::buildElmArray(sub, kind);
}

HPointer HeapStore::tuple(const Stack& s, size_t base, size_t n) {
    u32 mask = 0;
    for (size_t i = 0; i < n; ++i) mask |= static_cast<u32>(s.kind(base + i)) << (2 * i);
    return n == 2 ? alloc::tuple2(s.get(base), s.get(base + 1), mask)
                  : alloc::tuple3(s.get(base), s.get(base + 1), s.get(base + 2), mask);
}

HPointer HeapStore::record(const Stack& s, size_t base, size_t n) {
    if (n == 0) return alloc::emptyRecord();
    std::vector<Unboxable> values(n);
    std::vector<u8> kinds(n);
    for (size_t i = 0; i < n; ++i) {
        values[i] = s.get(base + i);
        kinds[i] = s.kind(base + i);
    }
    return alloc::record(values, kinds);
}

HPointer HeapStore::custom(u16 ctor, const Stack& s, size_t base, size_t n) {
    std::vector<Unboxable> values(n);
    std::vector<u8> kinds(n);
    for (size_t i = 0; i < n; ++i) {
        values[i] = s.get(base + i);
        kinds[i] = s.kind(base + i);
    }
    return alloc::custom(ctor, values, kinds);
}

HPointer HeapStore::custom1(u16 ctor, Unboxable v, u8 kind) { return alloc::custom1(ctor, v, kind); }

HPointer HeapStore::dict(const Stack& kv, size_t n) { return alloc::dictFromSorted(kv, 0, n); }

HPointer HeapStore::jsArray(const Stack& s, size_t base, size_t n) {
    alloc::RootedSlots slots(n);
    for (size_t i = 0; i < n; ++i) slots.push(s.get(base + i).p);
    return alloc::jsArrayOfSlots(slots, 0, n);
}

HPointer HeapStore::stringUtf16(const u16* units, size_t n) { return alloc::allocString(units, n); }

HPointer HeapStore::stringUtf8(const char* utf8, size_t n) { return alloc::allocStringFromUTF8(std::string(utf8, n)); }

HPointer HeapStore::bytes(size_t n, u8** out) {
    alloc::BlankByteBuffer b = alloc::allocByteBufferBlank(n);
    *out = b.bytes;
    return b.hp;
}

HPointer HeapStore::shrinkBytes(HPointer b, size_t n) {
    if (n == 0) return alloc::emptyBytes();
    alloc::RootedSlots keep(1);
    keep.push(b);
    u8* to = nullptr;
    HPointer exact = bytes(n, &to);
    std::memcpy(to, alloc::byteBufferView(Allocator::resolveFast(keep[0])).data, n);
    return exact;
}

HPointer HeapStore::lent(bool isString, ext::Buffer* buf, size_t n) {
    const size_t total = isString ? flatStringByteSize(n, sizeof(u16)) : (sizeof(ByteBuffer) + n + 7) & ~size_t(7);
    if (n == 0 || total < Allocator::instance().getLargeObjectThreshold()) {
        HPointer v;
        if (isString) {
            v = alloc::allocString(static_cast<const u16*>(buf->data), n);
        } else {
            u8* to = nullptr;
            v = bytes(n, &to);
            if (n) std::memcpy(to, buf->data, n);
        }
        ext::unref(buf);
        return v;
    }
    return Allocator::instance().allocExternalLarge(isString, buf, buf->data, n);
}

HPointer HeapStore::box(Unboxable v, u8 kind) { return alloc::boxElement(v, kind); }

HPointer HeapStore::dynamic(uint32_t typeId, Unboxable v, u8 kind) { return dyn::makeDynamicSlot(typeId, v, kind); }

// ---- The builder ----

template <class Store>
bool BasicBuilder<Store>::fail(std::string message, BuildError code) {
    if (code_ == BuildError::None) {
        const std::string at = path();
        error_ = at.empty() ? std::move(message) : message + " at " + at;
        code_ = code;
    }
    return false;
}

template <class Store>
bool BasicBuilder<Store>::storeOk() {
    if (store_.failed()) return fail("snapshot space is exhausted", BuildError::NoSpace);
    return true;
}

template <class Store>
std::string BasicBuilder<Store>::path() const {
    std::string out = "_";
    for (const Frame& f : frames_) {
        const size_t n = stack_.size() >= f.base ? stack_.size() - f.base : 0;
        switch (f.kind) {
            case FrameKind::Record:
                if (f.selected >= 0) {
                    const char* nm = tg::fieldName(tg::info(f.typeId).data.record.first_field +
                                                   static_cast<uint32_t>(f.selected));
                    out += std::string(".") + (nm ? nm : "?");
                }
                break;
            case FrameKind::Ctor:
                out += std::string(".") + (f.ctor ? tg::ctorName(f.ctor) : "?") + "[" + std::to_string(n) + "]";
                break;
            case FrameKind::Dict: out += (n % 2 == 0 ? "{key " : "{value ") + std::to_string(n / 2) + "}"; break;
            case FrameKind::JsonObject: out += "{" + std::to_string(n / 2) + "}"; break;
            case FrameKind::Just: out += ".Just"; break;
            default: out += "[" + std::to_string(n) + "]"; break;
        }
    }
    return out == "_" && frames_.empty() ? std::string() : out;
}

template <class Store>
uint8_t BasicBuilder<Store>::staticKind(uint32_t typeId) const {
    typeId = peel(typeId);
    if (!tg::valid(typeId)) return 0;
    const EcoTypeInfo& t = tg::info(typeId);
    if (t.kind != EcoTypeKind::Primitive) return 0;
    switch (t.data.primitive.prim_kind) {
    case EcoPrimKind::Int: return 1;
    case EcoPrimKind::Float: return 2;
    case EcoPrimKind::Char: return 3;
    default: return 0;
    }
}

template <class Store>
uint32_t BasicBuilder<Store>::expectedType() const {
    if (frames_.empty()) return stack_.size() == 0 ? rootType_ : tg::kNoType;
    const Frame& f = frames_.back();
    const size_t n = stack_.size() - f.base;
    switch (f.kind) {
        case FrameKind::List:
        case FrameKind::Array:
        case FrameKind::Set:
        case FrameKind::Wrap:
        case FrameKind::Just:
        case FrameKind::Dynamic: return f.elemType;
        case FrameKind::Dict: return n % 2 == 0 ? f.elemType : f.valueType;
        case FrameKind::Tuple:
            return n < f.expected ? tg::fieldType(tg::info(f.typeId).data.tuple.first_field + static_cast<uint32_t>(n))
                                  : tg::kNoType;
        case FrameKind::Record:
            return f.selected >= 0 ? tg::fieldType(tg::info(f.typeId).data.record.first_field +
                                                   static_cast<uint32_t>(f.selected))
                                   : tg::kNoType;
        case FrameKind::Ctor: return f.ctor && n < f.expected ? tg::ctorFieldType(f.ctor, static_cast<uint32_t>(n))
                                                             : tg::kNoType;
        case FrameKind::JsonArray:
        case FrameKind::JsonObject: return kJsonAny;
    }
    return tg::kNoType;
}

template <class Store>
bool BasicBuilder<Store>::expectPrim(EcoPrimKind prim, const char* what, bool* json) {
    *json = false;
    if (code_ != BuildError::None) return false;
    if (!frames_.empty() && frames_.back().kind == FrameKind::JsonObject && frames_.back().keyNext)
        return fail("a JSON object member needs its key first");
    const uint32_t e = expectedType();
    if (e == tg::kNoType) {
        // A full `Tuple` or `Ctor` frame refuses here. In a record with no field selected, `push` refuses. At the
        // outermost level the part is accepted, and `finish` refuses if it is one too many.
        if (!frames_.empty() && frames_.back().kind != FrameKind::Record && frames_.back().kind != FrameKind::List &&
            frames_.back().kind != FrameKind::Array && frames_.back().kind != FrameKind::Set &&
            frames_.back().kind != FrameKind::Dict)
            return fail(std::string("too many values: ") + what);
        return true;
    }
    if (isJsonType(e)) {
        if (prim == EcoPrimKind::Int || prim == EcoPrimKind::Float || prim == EcoPrimKind::Bool ||
            prim == EcoPrimKind::String) {
            *json = true;
            return true;
        }
        return fail(std::string("Expecting a JSON value, not ") + what);
    }
    const uint32_t t = peel(e);
    if (tg::valid(t) && tg::info(t).kind == EcoTypeKind::Primitive && tg::info(t).data.primitive.prim_kind == prim)
        return true;
    return fail("Expecting " + typeText(e) + ", not " + what);
}

template <class Store>
bool BasicBuilder<Store>::expectType(uint32_t* typeId, const char* what) {
    if (code_ != BuildError::None) return false;
    if (!frames_.empty() && frames_.back().kind == FrameKind::JsonObject && frames_.back().keyNext)
        return fail("a JSON object member needs its key first");
    const uint32_t e = expectedType();
    if (*typeId == tg::kNoType) {
        if (e == tg::kNoType || e == kJsonAny) return fail(std::string(what) + ": no type is expected here");
        *typeId = peel(e);
        return true;
    }
    if (e == tg::kNoType || e == *typeId || peel(e) == *typeId) return true;
    return fail("Expecting " + typeText(e) + ", not " + typeText(*typeId));
}

template <class Store>
bool BasicBuilder<Store>::customKindOk(uint32_t typeId, const char* what) {
    if (!tg::valid(typeId)) return fail(std::string(what) + ": not a type of the program's type table");
    EcoTypeKind k = tg::info(typeId).kind;
    if (k == EcoTypeKind::Custom || k == EcoTypeKind::Wrapper || k == EcoTypeKind::Nullable ||
        k == EcoTypeKind::Tagged)
        return true;
    return fail(std::string(what) + ": not a custom type");
}

template <class Store>
bool BasicBuilder<Store>::push(Unboxable v, uint8_t kind) {
    if (!storeOk()) return false;
    if (!frames_.empty() && frames_.back().kind == FrameKind::Record) {
        Frame& f = frames_.back();
        if (f.selected < 0) return fail("a record field's value without selectField");
        size_t at = f.base + static_cast<size_t>(f.selected);
        if (stack_.kind(at) != kind)
            return fail("a record field's value has the wrong kind for the field's type");
        stack_.set(at, v);
        f.seen[static_cast<size_t>(f.selected)] = true;
        f.filled++;
        f.selected = -1;
        return true;
    }
    if (!frames_.empty() && frames_.back().kind == FrameKind::JsonObject) frames_.back().keyNext = true;
    stack_.push(v, kind);
    return true;
}

template <class Store>
bool BasicBuilder<Store>::pushBoxed(HPointer v) { return push(boxedU(v), 0); }

template <class Store>
void BasicBuilder<Store>::jsonNumber(Unboxable v, uint8_t kind) {
    if (kind == 1) {
        pushBoxed(store_.custom1(json::kInt, v, 1));
    } else if (std::isnan(v.f)) {
        pushBoxed(hpFromBits(json::nullWord()));
    } else {
        pushBoxed(store_.custom1(json::kFloat, v, 2));
    }
}

template <class Store>
bool BasicBuilder<Store>::putInt(int64_t v) {
    bool j;
    if (!expectPrim(EcoPrimKind::Int, "an INT", &j)) return false;
    if (j) return jsonNumber(alloc::unboxedInt(v), 1), code_ == BuildError::None;
    return push(alloc::unboxedInt(v), 1);
}

template <class Store>
bool BasicBuilder<Store>::putFloat(double v) {
    bool j;
    if (!expectPrim(EcoPrimKind::Float, "a FLOAT", &j)) return false;
    if (j) return jsonNumber(alloc::unboxedFloat(v), 2), code_ == BuildError::None;
    return push(alloc::unboxedFloat(v), 2);
}

template <class Store>
bool BasicBuilder<Store>::putChar(uint32_t c) {
    bool j;
    if (!expectPrim(EcoPrimKind::Char, "a CHAR", &j)) return false;
    return push(alloc::unboxedChar(c), 3);
}

template <class Store>
bool BasicBuilder<Store>::putBool(bool v) {
    bool j;
    if (!expectPrim(EcoPrimKind::Bool, "a BOOL", &j)) return false;
    return pushBoxed(v ? alloc::elmTrue() : alloc::elmFalse());
}

template <class Store>
bool BasicBuilder<Store>::putUnit() {
    bool j;
    if (!expectPrim(EcoPrimKind::Unit, "()", &j)) return false;
    return pushBoxed(alloc::unit());
}

template <class Store>
bool BasicBuilder<Store>::putString(HPointer s) {
    bool j;
    if (!expectPrim(EcoPrimKind::String, "a STRING", &j)) return false;
    return pushBoxed(s);
}

template <class Store>
bool BasicBuilder<Store>::putStringUtf8(const char* utf8, size_t n) {
    bool j;
    if (!expectPrim(EcoPrimKind::String, "a STRING", &j)) return false;
    HPointer s = store_.stringUtf8(utf8, n);
    return pushBoxed(s);
}

template <class Store>
bool BasicBuilder<Store>::putStringUtf16(const u16* units, size_t n) {
    bool j;
    if (!expectPrim(EcoPrimKind::String, "a STRING", &j)) return false;
    HPointer s = store_.stringUtf16(units, n);
    return pushBoxed(s);
}

template <class Store>
bool BasicBuilder<Store>::putValue(HPointer v) {
    if (code_ != BuildError::None) return false;
    return pushBoxed(v);
}

template <class Store>
bool BasicBuilder<Store>::putValueSlot(tg::Slot s) {
    if (code_ != BuildError::None) return false;
    const uint32_t e = expectedType();
    if (e != tg::kNoType && !(isJsonType(e) && isJsonType(s.type)) && e != s.type && peel(e) != s.type)
        return fail("Expecting " + typeText(e) + ", not " + typeText(s.type));
    uint64_t out = 0;
    std::string err;
    if (!store_.copyValue(s, &out, &err)) {
        return fail(err, store_.failed() ? BuildError::NoSpace : BuildError::Type);
    }
    Unboxable u;
    std::memcpy(&u, &out, sizeof u);
    // The value keeps its slot kind, except that a raw one is boxed where the expected type is stored boxed. That is
    // so only if `s.kind` does not suit `s.type`: a raw value of a matching type is expected raw, in a Dynamic too.
    const uint8_t want = e == tg::kNoType ? s.kind : staticKind(e);
    if (s.kind != 0 && want == 0) return pushBoxed(store_.box(u, static_cast<u8>(s.kind)));
    return push(u, static_cast<uint8_t>(s.kind));
}

template <class Store>
bool BasicBuilder<Store>::putBytes(const uint8_t* data, size_t n) {
    if (code_ != BuildError::None) return false;
    const uint32_t e = expectedType();
    if (e != tg::kNoType && tg::builtinOf(peel(e)) != EcoBuiltin::Bytes)
        return fail("Expecting " + typeText(e) + ", not BYTES");
    u8* to = nullptr;
    HPointer b = store_.bytes(n, &to);
    if (!storeOk()) return false;
    if (n) std::memcpy(to, data, n);
    return pushBoxed(b);
}

template <class Store>
bool BasicBuilder<Store>::putBytesFill(size_t capacity, size_t (*fill)(uint8_t*, size_t, void*), void* user) {
    if (code_ != BuildError::None) return false;
    const uint32_t e = expectedType();
    if (e != tg::kNoType && tg::builtinOf(peel(e)) != EcoBuiltin::Bytes)
        return fail("Expecting " + typeText(e) + ", not BYTES");
    u8* to = nullptr;
    HPointer b = store_.bytes(capacity, &to);
    if (!storeOk()) return false;
    size_t w;
    {
        // Neither `b` nor `to` is rooted, so nothing may collect until `fill` returns.
        HostFillScope filling;
        w = fill(to, capacity, user);
    }
    if (w == kFillCancel) return fail("the fill was cancelled", BuildError::Cancelled);
    if (w > capacity) return fail("the fill wrote more than its capacity", BuildError::Overrun);
    if (w < capacity) b = store_.shrinkBytes(b, w);
    return pushBoxed(b);
}

template <class Store>
bool BasicBuilder<Store>::putBytesFillFrom(tg::Slot src, size_t capacity,
                                           size_t (*fill)(const uint8_t*, size_t, uint8_t*, size_t, void*),
                                           void* user) {
    if (code_ != BuildError::None) return false;
    const uint32_t e = expectedType();
    if (e != tg::kNoType && tg::builtinOf(peel(e)) != EcoBuiltin::Bytes)
        return fail("Expecting " + typeText(e) + ", not BYTES");
    if (tg::builtinOf(peel(src.type)) != EcoBuiltin::Bytes) return fail("the source of a fill must be BYTES");
    // The source is on the stack during the allocation, so that a store that may collect keeps it current, and is read
    // back after it.
    const size_t mark = stack_.size();
    {
        Unboxable u;
        std::memcpy(&u, &src.bits, sizeof u);
        stack_.push(u, 0);
    }
    u8* to = nullptr;
    HPointer b = store_.bytes(capacity, &to);
    src.bits = hpBits(stack_.get(mark).p);
    stack_.truncate(mark);
    if (!storeOk()) return false;
    alloc::ByteBufferView in{nullptr, 0};
    if (!isConstantBits(src.bits)) in = alloc::byteBufferView(Allocator::resolveFast(hpFromBits(src.bits)));
    size_t w;
    {
        // Neither value is rooted, so nothing may collect until `fill` returns.
        HostFillScope filling;
        w = fill(in.data, in.length, to, capacity, user);
    }
    if (w == kFillCancel) return fail("the fill was cancelled", BuildError::Cancelled);
    if (w > capacity) return fail("the fill wrote more than its capacity", BuildError::Overrun);
    if (w < capacity) b = store_.shrinkBytes(b, w);
    return pushBoxed(b);
}

template <class Store>
bool BasicBuilder<Store>::putBytesLent(const uint8_t* data, size_t n, void (*release)(void*), void* ctx) {
    if (code_ != BuildError::None) return false;
    const uint32_t e = expectedType();
    if (e != tg::kNoType && tg::builtinOf(peel(e)) != EcoBuiltin::Bytes)
        return fail("Expecting " + typeText(e) + ", not BYTES");
    if (data == nullptr && n != 0) return fail("lent bytes with a null address");
    HPointer b = store_.lent(false, ext::make(data, n, release, ctx, /*hostLent=*/true), n);
    if (!storeOk()) return false;
    return pushBoxed(b);
}

template <class Store>
bool BasicBuilder<Store>::putStringUtf16Lent(const u16* units, size_t n, void (*release)(void*), void* ctx) {
    bool j;
    if (!expectPrim(EcoPrimKind::String, "a STRING", &j)) return false;
    if (units == nullptr && n != 0) return fail("a lent String with a null address");
    HPointer s = store_.lent(true, ext::make(units, n * sizeof(u16), release, ctx, /*hostLent=*/true), n);
    if (!storeOk()) return false;
    return pushBoxed(s);
}

template <class Store>
bool BasicBuilder<Store>::putCtor(std::string_view ctorName) {
    uint32_t t = tg::kNoType;
    if (!expectType(&t, "a constructor")) return false;
    const size_t before = frames_.size();
    if (!beginCtor(t, ctorName)) return false;
    if (frames_.size() != before) return fail("the constructor `" + std::string(ctorName) + "` has arguments");
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginList(uint32_t typeId) {
    if (!expectType(&typeId, "a LIST")) return false;
    if (!tg::valid(typeId) || tg::info(typeId).kind != EcoTypeKind::List) return fail("Expecting " + typeText(typeId) + ", not a LIST");
    Frame f{FrameKind::List, typeId, static_cast<uint32_t>(stack_.size()), 0};
    f.elemType = tg::info(typeId).data.list.elem_type_id;
    frames_.push_back(std::move(f));
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginArray(uint32_t typeId) {
    if (!expectType(&typeId, "an ARRAY")) return false;
    if (!tg::valid(typeId) || tg::builtinOf(typeId) != EcoBuiltin::Array) return fail("Expecting " + typeText(typeId) + ", not an ARRAY");
    Frame f{FrameKind::Array, typeId, static_cast<uint32_t>(stack_.size()), 0};
    f.elemType = tg::arrayElemType(typeId);
    frames_.push_back(std::move(f));
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginTuple(uint32_t typeId) {
    if (!expectType(&typeId, "a TUPLE")) return false;
    if (!tg::valid(typeId) || tg::info(typeId).kind != EcoTypeKind::Tuple) return fail("Expecting " + typeText(typeId) + ", not a TUPLE");
    frames_.push_back(
        Frame{FrameKind::Tuple, typeId, static_cast<uint32_t>(stack_.size()), tg::info(typeId).data.tuple.arity});
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginRecord(uint32_t typeId) {
    if (!expectType(&typeId, "a RECORD")) return false;
    if (!tg::valid(typeId) || tg::info(typeId).kind != EcoTypeKind::Record) return fail("Expecting " + typeText(typeId) + ", not a RECORD");
    const EcoTypeInfo& t = tg::info(typeId);
    Frame f{FrameKind::Record, typeId, static_cast<uint32_t>(stack_.size()), t.data.record.field_count};
    f.seen.assign(t.data.record.field_count, false);
    // One placeholder for each slot, in layout order, of the slot kind that the field's type is stored in, because the
    // kind of a stack element is fixed when it is pushed. A boxed one holds unit until it is set, because the collector
    // reads it.
    for (uint32_t i = 0; i < t.data.record.field_count; ++i) {
        uint8_t k = staticKind(tg::fieldType(t.data.record.first_field + i));
        Unboxable u;
        if (k == 0) {
            u.p = alloc::unit();
        } else {
            u.i = 0;
        }
        stack_.push(u, k);
    }
    frames_.push_back(std::move(f));
    return true;
}

template <class Store>
bool BasicBuilder<Store>::selectField(std::string_view name) {
    if (code_ != BuildError::None) return false;
    if (frames_.empty() || frames_.back().kind != FrameKind::Record) return fail("selectField outside a record");
    const EcoTypeInfo& t = tg::info(frames_.back().typeId);
    for (uint32_t i = 0; i < t.data.record.field_count; ++i) {
        const char* n = tg::fieldName(t.data.record.first_field + i);
        if (n && name == n) return selectSlot(i);
    }
    return fail("Expecting " + typeText(frames_.back().typeId) + ", which has no field `" + std::string(name) + "`");
}

template <class Store>
bool BasicBuilder<Store>::selectSlot(uint32_t slot) {
    if (code_ != BuildError::None) return false;
    if (frames_.empty() || frames_.back().kind != FrameKind::Record) return fail("selectSlot outside a record");
    Frame& f = frames_.back();
    const EcoTypeInfo& t = tg::info(f.typeId);
    if (slot >= t.data.record.field_count) return fail("selectSlot: no such field");
    if (f.seen[slot]) {
        const char* n = tg::fieldName(t.data.record.first_field + slot);
        return fail("the record field `" + std::string(n ? n : "?") + "` is given twice");
    }
    f.selected = static_cast<int32_t>(slot);
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginCtor(uint32_t typeId, std::string_view ctorName) {
    // Whether the compiler erased a type must not show here, so the constructor of an erased type is looked for before
    // those of the type inside it.
    if (typeId == tg::kNoType && isErased(expectedType())) {
        const char* n = tg::ctorName(tg::ctorAt(tg::info(expectedType()), 0));
        if (n && ctorName == n) typeId = expectedType();
    }
    if (!expectType(&typeId, "a constructor")) return false;
    if (!customKindOk(typeId, "beginCtor")) return false;
    const EcoTypeInfo& t = tg::info(typeId);
    const uint32_t start = static_cast<uint32_t>(stack_.size());
    if (t.kind == EcoTypeKind::Nullable) {
        // The value of one constructor is the type's null word, and that of the other is its field. The low 20 bits of
        // `null_name` are the name's index.
        const auto& nl = t.data.nullable;
        const char* nullName = tg::string(nl.null_name & 0xFFFFFu);
        const char* valueName = tg::string(nl.value_name);
        if (nullName && ctorName == nullName) return pushBoxed(hpFromBits(nullableNullWord(nl.null_name)));
        if (!valueName || ctorName != valueName)
            return fail(typeText(typeId) + " has no constructor `" + std::string(ctorName) + "`");
        Frame f{FrameKind::Wrap, typeId, start, 1};
        f.boxedOnly = true;
        f.elemType = nl.field_type_id;
        frames_.push_back(std::move(f));
        return true;
    }
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const EcoCtorInfo* c = tg::ctorAt(t, i);
        const char* n = tg::ctorName(c);
        if (!n || ctorName != n) continue;
        uint32_t fields = tg::ctorFieldCount(c);
        if (fields == 0) {
            // `Nothing` is the Empty constant here. Any other constructor without fields is its null-cons word, to
            // which a Tagged type adds nothing: the index is already in those bits.
            if (t.kind == EcoTypeKind::Custom && tg::builtinOf(typeId) == EcoBuiltin::Maybe)
                return pushBoxed(alloc::nothing());
            return pushBoxed(hpFromBits(nullConsWordFor(c->ctor_id)));
        }
        if (t.kind == EcoTypeKind::Wrapper && tg::builtinOf(typeId) != EcoBuiltin::Set) {
            Frame f{FrameKind::Wrap, typeId, start, 1};
            f.elemType = tg::ctorFieldType(c, 0);
            frames_.push_back(std::move(f));
            return true;
        }
        if (t.kind == EcoTypeKind::Tagged && tg::ctorIsBare(c)) {
            // The value is the field's word with the constructor's id added, so the field must be boxed.
            Frame f{FrameKind::Wrap, typeId, start, 1};
            f.ctorId = static_cast<uint16_t>(c->ctor_id);
            f.tagged = true;
            f.boxedOnly = true;
            f.elemType = tg::ctorFieldType(c, 0);
            frames_.push_back(std::move(f));
            return true;
        }
        Frame f{FrameKind::Ctor, typeId, start, fields};
        f.ctorId = static_cast<uint16_t>(c->ctor_id);
        f.ctor = c;
        // In a Tagged type the word that refers to a constructor's own object carries the id too. For id 0 there is
        // nothing to add.
        f.tagged = t.kind == EcoTypeKind::Tagged && c->ctor_id != 0;
        frames_.push_back(std::move(f));
        return true;
    }
    return fail(typeText(typeId) + " has no constructor `" + std::string(ctorName) + "`");
}

template <class Store>
bool BasicBuilder<Store>::beginCtorIndex(uint32_t typeId, uint32_t index) {
    // The index counts the constructors of the expected type itself, also if that is erased.
    if (typeId == tg::kNoType && isErased(expectedType())) typeId = expectedType();
    if (!expectType(&typeId, "a constructor")) return false;
    if (!customKindOk(typeId, "beginCtor")) return false;
    const EcoTypeInfo& t = tg::info(typeId);
    const char* name = nullptr;
    if (t.kind == EcoTypeKind::Nullable) {
        const uint32_t nn = t.data.nullable.null_name;
        const bool nullFirst = nullableNullFirst(nn);
        if (index > 1) return fail(typeText(typeId) + " has no constructor " + std::to_string(index));
        name = ((index == 0) == nullFirst) ? tg::string(nn & 0xFFFFFu) : tg::string(t.data.nullable.value_name);
    } else {
        if (index >= t.data.custom.ctor_count) return fail(typeText(typeId) + " has no constructor " + std::to_string(index));
        name = tg::ctorName(tg::ctorAt(t, index));
    }
    return beginCtor(typeId, name ? name : "");
}

template <class Store>
bool BasicBuilder<Store>::beginMaybe(uint32_t typeId, bool just) {
    if (!expectType(&typeId, "a MAYBE")) return false;
    if (!tg::valid(typeId) || tg::builtinOf(typeId) != EcoBuiltin::Maybe) return fail("Expecting " + typeText(typeId) + ", not a MAYBE");
    if (!customKindOk(typeId, "beginMaybe")) return false;
    if (tg::info(typeId).kind != EcoTypeKind::Custom) return beginCtor(typeId, just ? "Just" : "Nothing");
    if (!just) return pushBoxed(alloc::nothing());
    Frame f{FrameKind::Just, typeId, static_cast<uint32_t>(stack_.size()), 1};
    f.ctorId = 0;  // `Just` is constructor 0 of `Maybe`.
    const EcoTypeInfo& t = tg::info(typeId);
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const EcoCtorInfo* c = tg::ctorAt(t, i);
        if (c && tg::ctorFieldCount(c) == 1) f.elemType = tg::ctorFieldType(c, 0);
    }
    frames_.push_back(std::move(f));
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginDict(uint32_t typeId) {
    if (!expectType(&typeId, "a DICT")) return false;
    if (!tg::valid(typeId) || tg::builtinOf(typeId) != EcoBuiltin::Dict) return fail("Expecting " + typeText(typeId) + ", not a DICT");
    Frame f{FrameKind::Dict, typeId, static_cast<uint32_t>(stack_.size()), 0};
    f.elemType = tg::dictKeyType(typeId);
    f.valueType = tg::dictValueType(typeId);
    frames_.push_back(std::move(f));
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginSet(uint32_t typeId) {
    if (!expectType(&typeId, "a SET")) return false;
    if (!tg::valid(typeId) || tg::builtinOf(typeId) != EcoBuiltin::Set) return fail("Expecting " + typeText(typeId) + ", not a SET");
    Frame f{FrameKind::Set, typeId, static_cast<uint32_t>(stack_.size()), 0};
    f.elemType = tg::dictKeyType(tg::setDictType(typeId));
    frames_.push_back(std::move(f));
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginDynamic(uint32_t inner) {
    uint32_t t = tg::kNoType;
    if (!expectType(&t, "a DYNAMIC")) return false;
    if (!tg::valid(t) || tg::builtinOf(t) != EcoBuiltin::Dynamic) return fail("Expecting " + typeText(t) + ", not a DYNAMIC");
    if (!tg::valid(inner)) return fail("a Dynamic of a type the program does not have");
    if (tg::isFunctionBearing(inner) || tg::info(inner).kind == EcoTypeKind::Function)
        return fail("a Dynamic cannot hold " + typeText(inner) + " from a host");
    Frame f{FrameKind::Dynamic, t, static_cast<uint32_t>(stack_.size()), 1};
    f.elemType = inner;
    frames_.push_back(std::move(f));
    return true;
}

template <class Store>
bool BasicBuilder<Store>::putJsonNull() {
    if (code_ != BuildError::None) return false;
    if (!frames_.empty() && frames_.back().kind == FrameKind::JsonObject && frames_.back().keyNext)
        return fail("a JSON object member needs its key first");
    if (!isJsonType(expectedType())) return fail("Expecting " + typeText(expectedType()) + ", not null");
    return pushBoxed(hpFromBits(json::nullWord()));
}

template <class Store>
bool BasicBuilder<Store>::beginJsonArray() {
    if (code_ != BuildError::None) return false;
    if (!frames_.empty() && frames_.back().kind == FrameKind::JsonObject && frames_.back().keyNext)
        return fail("a JSON object member needs its key first");
    if (!isJsonType(expectedType())) return fail("Expecting " + typeText(expectedType()) + ", not a JSON array");
    frames_.push_back(Frame{FrameKind::JsonArray, tg::kNoType, static_cast<uint32_t>(stack_.size()), 0});
    return true;
}

template <class Store>
bool BasicBuilder<Store>::beginJsonObject() {
    if (code_ != BuildError::None) return false;
    if (!frames_.empty() && frames_.back().kind == FrameKind::JsonObject && frames_.back().keyNext)
        return fail("a JSON object member needs its key first");
    if (!isJsonType(expectedType())) return fail("Expecting " + typeText(expectedType()) + ", not a JSON object");
    frames_.push_back(Frame{FrameKind::JsonObject, tg::kNoType, static_cast<uint32_t>(stack_.size()), 0});
    return true;
}

template <class Store>
bool BasicBuilder<Store>::jsonKeyUtf8(const char* utf8, size_t n) {
    if (code_ != BuildError::None) return false;
    if (frames_.empty() || frames_.back().kind != FrameKind::JsonObject || !frames_.back().keyNext)
        return fail("a JSON key outside an object, or two keys in a row");
    HPointer k = store_.stringUtf8(utf8, n);
    if (!storeOk()) return false;
    stack_.push(boxedU(k), 0);
    frames_.back().keyNext = false;
    return true;
}

template <class Store>
bool BasicBuilder<Store>::jsonKeyUtf16(const u16* units, size_t n) {
    if (code_ != BuildError::None) return false;
    if (frames_.empty() || frames_.back().kind != FrameKind::JsonObject || !frames_.back().keyNext)
        return fail("a JSON key outside an object, or two keys in a row");
    HPointer k = store_.stringUtf16(units, n);
    if (!storeOk()) return false;
    stack_.push(boxedU(k), 0);
    frames_.back().keyNext = false;
    return true;
}

template <class Store>
HPointer BasicBuilder<Store>::arrayForm(const Stack& s, size_t base, size_t n) {
    const size_t F = json::chunkSize();
    if (n <= F) {
        HPointer arr = store_.jsArray(s, base, n);
        return store_.custom1(json::kArray, boxedU(arr), 0);
    }
    Stack chunks;
    for (size_t lo = 0; lo < n; lo += F) chunks.push(boxedU(store_.jsArray(s, base + lo, std::min(F, n - lo))), 0);
    HPointer index = store_.jsArray(chunks, 0, chunks.size());
    Stack f;
    f.push(boxedU(index), 0);
    f.push(alloc::unboxedInt(static_cast<i64>(n)), 1);
    return store_.custom(json::kArrayChunked, f, 0, 2);
}

template <class Store>
bool BasicBuilder<Store>::end() {
    if (code_ != BuildError::None) return false;
    if (frames_.empty()) return fail("end without an open container");
    Frame f = frames_.back();
    const size_t base = f.base;
    const size_t n = stack_.size() - base;
    HPointer built;

    switch (f.kind) {
    case FrameKind::List:
    case FrameKind::Array: {
        uint8_t kind = staticKind(f.elemType);
        for (size_t i = 0; i < n; ++i) {
            if (stack_.kind(base + i) != kind) return fail("an element has the wrong kind for the element type");
        }
        built = f.kind == FrameKind::List ? store_.list(stack_, base, n) : store_.array(stack_, base, n, kind);
        break;
    }
    case FrameKind::Tuple: {
        if (n != f.expected) return fail("a tuple needs exactly its arity of values", BuildError::Incomplete);
        built = store_.tuple(stack_, base, n);
        break;
    }
    case FrameKind::Record: {
        if (f.selected >= 0 || f.filled != f.expected) {
            const EcoTypeInfo& t = tg::info(f.typeId);
            for (uint32_t i = 0; i < f.seen.size(); ++i)
                if (!f.seen[i]) {
                    const char* fn = tg::fieldName(t.data.record.first_field + i);
                    return fail("the record field `" + std::string(fn ? fn : "?") + "` is missing",
                                BuildError::Incomplete);
                }
            return fail("a record field was selected but not given", BuildError::Incomplete);
        }
        built = store_.record(stack_, base, n);
        break;
    }
    case FrameKind::Ctor:
    case FrameKind::Just: {
        if (n != f.expected) return fail("a constructor needs exactly its number of arguments", BuildError::Incomplete);
        built = store_.custom(f.ctorId, stack_, base, n);
        if (f.tagged) built = hpFromBits(hpBits(built) | (static_cast<uint64_t>(f.ctorId) << 43));
        break;
    }
    case FrameKind::Wrap: {
        if (n != 1) return fail("a constructor needs exactly its number of arguments", BuildError::Incomplete);
        Unboxable v = stack_.get(base);
        const uint8_t kind = stack_.kind(base);
        if (f.boxedOnly && kind != 0) return fail("an optimised constructor's argument must be boxed");
        if (f.tagged) v.p = hpFromBits(hpBits(v.p) | (static_cast<uint64_t>(f.ctorId) << 43));
        stack_.truncate(base);
        frames_.pop_back();
        return push(v, kind);
    }
    case FrameKind::Dynamic: {
        if (n != 1) return fail("a Dynamic needs its value", BuildError::Incomplete);
        built = store_.dynamic(f.elemType, stack_.get(base), stack_.kind(base));
        break;
    }
    case FrameKind::JsonArray: {
        built = arrayForm(stack_, base, n);
        break;
    }
    case FrameKind::JsonObject: {
        if (!f.keyNext) return fail("a JSON key without its value", BuildError::Incomplete);
        // First the members without duplicates, in `order`, then a split of those by whether the key is an array index.
        const size_t m = n / 2;
        std::vector<size_t> order;
        order.reserve(m);
        for (size_t i = 0; i < m; ++i) {
            const uint64_t k = hpBits(stack_.get(base + 2 * i).p);
            bool dup = false;
            for (size_t& j : order) {
                if (sameString(hpBits(stack_.get(base + 2 * j).p), k)) {
                    j = i;   // The later member takes the earlier one's place.
                    dup = true;
                    break;
                }
            }
            if (!dup) order.push_back(i);
        }
        std::vector<std::pair<uint32_t, size_t>> indexed;
        std::vector<size_t> named;
        for (size_t i : order) {
            uint32_t ix;
            if (arrayIndexKey(hpBits(stack_.get(base + 2 * i).p), &ix)) {
                indexed.emplace_back(ix, i);
            } else {
                named.push_back(i);
            }
        }
        std::sort(indexed.begin(), indexed.end());
        Stack vals, keys;
        for (auto& [ix, i] : indexed) {
            keys.push(stack_.get(base + 2 * i), 0);
            vals.push(stack_.get(base + 2 * i + 1), 0);
        }
        for (size_t i : named) {
            keys.push(stack_.get(base + 2 * i), 0);
            vals.push(stack_.get(base + 2 * i + 1), 0);
        }
        HPointer valuesForm = arrayForm(vals, 0, vals.size());
        Stack pair;
        pair.push(boxedU(valuesForm), 0);   // Kept current while the array of keys is made.
        HPointer keysForm = arrayForm(keys, 0, keys.size());
        pair.push(boxedU(keysForm), 0);
        Stack obj;
        obj.push(pair.get(1), 0);
        obj.push(pair.get(0), 0);
        built = store_.custom(json::kObject, obj, 0, 2);
        break;
    }
    case FrameKind::Dict:
    case FrameKind::Set: {
        const bool isDict = f.kind == FrameKind::Dict;
        const uint32_t keyType = f.elemType;
        const size_t stride = isDict ? 2 : 1;
        if (n % stride != 0) return fail("a Dict needs a value for every key", BuildError::Incomplete);
        const size_t entries = n / stride;
        // The sort is stable, so of equal keys the last given stays last.
        std::vector<size_t> order(entries);
        for (size_t i = 0; i < entries; ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            size_t ka = base + a * stride, kb = base + b * stride;
            return alloc::compareComparable(stack_.get(ka), stack_.kind(ka), stack_.get(kb), stack_.kind(kb), keyType) < 0;
        });
        Stack kv(entries * 2);
        for (size_t j = 0; j < entries; ++j) {
            // Only the last of a run of equal keys is kept.
            if (j + 1 < entries) {
                size_t ka = base + order[j] * stride, kb = base + order[j + 1] * stride;
                if (alloc::compareComparable(stack_.get(ka), stack_.kind(ka), stack_.get(kb), stack_.kind(kb), keyType) == 0)
                    continue;
            }
            size_t at = base + order[j] * stride;
            kv.push(stack_.get(at), stack_.kind(at));
            if (isDict) {
                kv.push(stack_.get(at + 1), stack_.kind(at + 1));
            } else {
                kv.push(boxedU(alloc::unit()), 0);
            }
        }
        built = store_.dict(kv, kv.size() / 2);
        // A Set whose type the compiler erased is its Dict. Any other is a `Custom` around the Dict.
        if (!isDict && tg::info(f.typeId).kind != EcoTypeKind::Wrapper) {
            const EcoCtorInfo* setCtor = tg::ctorAt(tg::info(f.typeId), 0);
            built = store_.custom1(static_cast<u16>(setCtor ? setCtor->ctor_id : 0), boxedU(built), 0);
        }
        break;
    }
    }

    if (!storeOk()) return false;
    stack_.truncate(base);
    frames_.pop_back();
    return pushBoxed(built);
}

template <class Store>
bool BasicBuilder<Store>::finish(HPointer* out) {
    if (code_ != BuildError::None) return false;
    if (!frames_.empty()) return fail("finish with a container still open", BuildError::Incomplete);
    if (stack_.size() != 1)
        return fail(stack_.empty() ? "finish with no value built" : "finish with more than one value",
                    BuildError::Incomplete);
    *out = store_.box(stack_.get(0), stack_.kind(0));
    return storeOk();
}

template <class Store>
bool BasicBuilder<Store>::finishSlot(tg::Slot* out) {
    if (code_ != BuildError::None) return false;
    if (!frames_.empty()) return fail("finish with a container still open", BuildError::Incomplete);
    if (stack_.size() != 1)
        return fail(stack_.empty() ? "finish with no value built" : "finish with more than one value",
                    BuildError::Incomplete);
    Unboxable u = stack_.get(0);
    std::memcpy(&out->bits, &u, sizeof(uint64_t));
    out->kind = stack_.kind(0);
    out->type = rootType_;
    return storeOk();
}

template class BasicBuilder<HeapStore>;
template class BasicBuilder<snapshot::SnapshotStore>;
template class BasicBuilder<DirectStore>;

}  // namespace dyn
}  // namespace Elm
