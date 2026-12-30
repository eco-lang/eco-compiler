#include "JsonMapping.hpp"

#include "Crc32c.hpp"
#include "HeapHelpers.hpp"
#include "StringOps.hpp"
#include "ThreadLocalHeap.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Elm {
namespace json {

// ---- Constructors -----------------------------------------------------------------------------------------

HPointer makeInt(i64 v) { return alloc::custom1(kInt, alloc::unboxedInt(v), 1); }

HPointer makeFloat(f64 v) {
    if (std::isnan(v)) return hpFromBits(nullWord());
    return alloc::custom1(kFloat, alloc::unboxedFloat(v), 2);
}

namespace {

/// Returns an ElmArray of the `n` words in `s` from slot `from` on. A GC point.
HPointer elmArrayOfSlots(alloc::RootedSlots& s, size_t from, size_t n) {
    HPointer arr = alloc::allocArray(n);
    ElmArray* a = static_cast<ElmArray*>(Allocator::resolveFast(arr));
    // `s` is read only now, because the allocation may have updated its slots.
    for (size_t i = 0; i < n; ++i) a->elements[i].p = s[from + i];
    a->length = static_cast<u32>(n);
    return arr;
}

/// Returns a `Custom` with the tag `ctor` and the boxed fields `a` and `b`. A GC point; the function roots `a` and `b`
/// itself.
HPointer custom2(u16 ctor, HPointer a, HPointer b) {
    uint64_t roots[2] = {hpBits(a), hpBits(b)};
    Custom* obj = static_cast<Custom*>(eco_alloc_with_roots(Tag_Custom, wideByteSize(Tag_Custom, 2), roots, 2, 0x3));
    obj->ctor = ctor;
    obj->unboxed = 0;
    obj->values[0].p = hpFromBits(roots[0]);
    obj->values[1].p = hpFromBits(roots[1]);
    return Allocator::instance().wrap(obj);
}

}  // namespace

HPointer buildArrayForm(alloc::RootedSlots& s, size_t from, size_t n) {
    const size_t F = chunkSize();
    if (n <= F) {
        HPointer arr = elmArrayOfSlots(s, from, n);
        return alloc::custom1(kArray, alloc::boxed(arr), 0);
    }
    const size_t base = s.size();
    for (size_t lo = 0; lo < n; lo += F) {
        HPointer chunk = elmArrayOfSlots(s, from + lo, std::min(F, n - lo));
        s.push(chunk);
    }
    HPointer index = elmArrayOfSlots(s, base, s.size() - base);
    s.truncate(base);
    return alloc::custom(kArrayChunked, {alloc::boxed(index), alloc::unboxedInt(static_cast<i64>(n))}, 0x4);
}

HPointer buildObjectForm(alloc::RootedSlots& s, size_t from, size_t m) {
    HPointer values = buildArrayForm(s, from, m);
    s.push(values);
    HPointer keys = buildArrayForm(s, from + m, m);
    HPointer valuesNow = s[s.size() - 1];
    s.truncate(s.size() - 1);
    return custom2(kObject, keys, valuesNow);
}

HPointer buildObjectFormWithKeys(HPointer keys, HPointer values) { return custom2(kObject, keys, values); }

HPointer makeView(uint32_t typeId, HPointer payload) {
    // The mask marks only the payload as a root: slot 0, the type id, is a raw Int.
    uint64_t roots[2] = {static_cast<uint64_t>(typeId), hpBits(payload)};
    Custom* obj = static_cast<Custom*>(eco_alloc_with_roots(Tag_Custom, wideByteSize(Tag_Custom, 2), roots, 2, 0x2));
    obj->ctor = kView;
    obj->unboxed = 0x1;
    obj->values[0].i = static_cast<i64>(roots[0]);
    obj->values[1].p = hpFromBits(roots[1]);
    return Allocator::instance().wrap(obj);
}

// ---- Strings ----------------------------------------------------------------------------------------------

namespace {

/// Calls `f` with each UTF-16 unit of `s`, a `u16`, in order. `f` must not run a GC point.
///
/// UTF-8 text must be well formed; nothing here checks it. No byte past its end is read in any case.
template <class F>
void forEachUnit(const Str& s, F&& f) {
    switch (s.form) {
    case Str::Form::Word: {
        void* p = stringObj(s.word);
        if (!p) return;
        StringOps::forEachSegmentEx(
            p,
            [&](const u16* u, size_t n) {
                for (size_t i = 0; i < n; ++i) f(u[i]);
            },
            [&](const u8* b, size_t n) {
                for (size_t i = 0; i < n; ++i) f(static_cast<u16>(b[i]));
            });
        return;
    }
    case Str::Form::CodePoint:
        if (s.cp >= 0x10000) {
            f(static_cast<u16>(0xD800 + ((s.cp - 0x10000) >> 10)));
            f(static_cast<u16>(0xDC00 + ((s.cp - 0x10000) & 0x3FF)));
        } else {
            f(static_cast<u16>(s.cp));
        }
        return;
    case Str::Form::Utf8: {
        const auto* p = reinterpret_cast<const unsigned char*>(s.utf8);
        for (size_t i = 0; i < s.len;) {
            uint32_t c = p[i];
            size_t k = 1;
            if (c >= 0xF0 && i + 3 < s.len + 0) {
                c = ((c & 0x07u) << 18) | ((p[i + 1] & 0x3Fu) << 12) | ((p[i + 2] & 0x3Fu) << 6) | (p[i + 3] & 0x3Fu);
                k = 4;
            } else if (c >= 0xE0 && i + 2 < s.len) {
                c = ((c & 0x0Fu) << 12) | ((p[i + 1] & 0x3Fu) << 6) | (p[i + 2] & 0x3Fu);
                k = 3;
            } else if (c >= 0xC0 && i + 1 < s.len) {
                c = ((c & 0x1Fu) << 6) | (p[i + 1] & 0x3Fu);
                k = 2;
            }
            if (c >= 0x10000) {
                f(static_cast<u16>(0xD800 + ((c - 0x10000) >> 10)));
                f(static_cast<u16>(0xDC00 + ((c - 0x10000) & 0x3FF)));
            } else {
                f(static_cast<u16>(c));
            }
            i += k;
        }
        return;
    }
    }
}

}  // namespace

void appendUnits(const Str& s, std::u16string& out) {
    forEachUnit(s, [&](u16 u) { out.push_back(static_cast<char16_t>(u)); });
}

size_t strLength(const Str& s) {
    if (s.form == Str::Form::Word) {
        void* p = stringObj(s.word);
        return p ? static_cast<size_t>(StringOps::length(p)) : 0;
    }
    size_t n = 0;
    forEachUnit(s, [&](u16) { ++n; });
    return n;
}

uint32_t strRaw(const Str& s) {
    uint32_t raw = crc32c::kEmpty;
    u16 buf[64];
    size_t k = 0;
    forEachUnit(s, [&](u16 u) {
        buf[k++] = u;
        if (k == 64) {
            raw = crc32c::update16(raw, buf, k);
            k = 0;
        }
    });
    if (k) raw = crc32c::update16(raw, buf, k);
    return raw;
}

bool strEqualWord(const Str& s, uint64_t word) {
    if (s.form == Str::Form::Word) return stringsEqual(s.word, word);
    void* p = stringObj(word);
    const size_t wl = p ? static_cast<size_t>(StringOps::length(p)) : 0;
    bool ascii = s.form == Str::Form::Utf8;
    for (size_t i = 0; ascii && i < s.len; ++i) ascii = static_cast<unsigned char>(s.utf8[i]) < 0x80;
    std::u16string units;
    const u8* bytes = nullptr;
    size_t len;
    if (ascii) {
        bytes = reinterpret_cast<const u8*>(s.utf8);
        len = s.len;
    } else {
        appendUnits(s, units);
        len = units.size();
    }
    if (len != wl) return false;
    if (len == 0) return true;
    size_t at = 0;
    bool same = true;
    auto unitAt = [&](size_t i) -> u16 { return bytes ? bytes[i] : static_cast<u16>(units[i]); };
    StringOps::forEachSegmentEx(
        p,
        [&](const u16* u, size_t k) {
            for (size_t i = 0; i < k && same; ++i) same = u[i] == unitAt(at++);
        },
        [&](const u8* b, size_t k) {
            for (size_t i = 0; i < k && same; ++i) same = b[i] == unitAt(at++);
        });
    return same;
}

bool strEqual(const Str& a, const Str& b) {
    if (a.form == Str::Form::Word && b.form == Str::Form::Word) return stringsEqual(a.word, b.word);
    std::u16string x, y;
    appendUnits(a, x);
    appendUnits(b, y);
    return x == y;
}

int strCompare(const Str& a, const Str& b) {
    if (a.form == Str::Form::Word && b.form == Str::Form::Word) return stringsCompare(a.word, b.word);
    std::u16string x, y;
    appendUnits(a, x);
    appendUnits(b, y);
    return x.compare(y);
}

// ---- Nodes ------------------------------------------------------------------------------------------------

namespace {

/// Returns the node of a null.
Node scalarNull() {
    Node n;
    n.kind = NodeKind::Null;
    return n;
}

/// Returns the node of the string `s`.
Node scalarString(const Str& s) {
    Node n;
    n.kind = NodeKind::String;
    n.str = s;
    if (s.form == Str::Form::Word) n.word = s.word;
    return n;
}

/// Returns the text in the sentinel for the type `id`. It is good for as long as the calling thread runs, so a node may
/// point to it.
///
/// Each thread keeps the texts it has made, by type id, and does not make one again when another type graph is
/// registered.
const char* sentinelText(uint32_t id) {
    // Only a pointer to the map is thread-local, because a program that is loaded as a shared library has little room
    // for thread-local storage.
    static thread_local std::unique_ptr<std::unordered_map<uint32_t, std::string>> cachePtr;
    if (!cachePtr) cachePtr = std::make_unique<std::unordered_map<uint32_t, std::string>>();
    std::unordered_map<uint32_t, std::string>& cache = *cachePtr;
    auto it = cache.find(id);
    if (it == cache.end()) {
        std::string t = "Json.Auto cannot encode ";
        tg::appendTypeName(id, t);
        it = cache.emplace(id, std::move(t)).first;
    }
    return it->second.c_str();
}

/// Returns the node of the sentinel for the type of `s`.
Node sentinel(const tg::Slot& s) {
    Node n;
    n.src = Node::Src::Sentinel;
    n.kind = NodeKind::Object;
    n.slot = s;
    return n;
}

/// Returns a node of the kind `kind`, an array or object, whose contents are in `s` in the way that `src` says.
Node container(Node::Src src, NodeKind kind, const tg::Slot& s) {
    Node n;
    n.src = src;
    n.kind = kind;
    n.slot = s;
    return n;
}

/// Returns whether `type` is the primitive type `k`. False for an id that is not `tg::valid`.
bool isPrim(uint32_t type, EcoPrimKind k) {
    if (!tg::valid(type)) return false;
    const EcoTypeInfo& t = tg::info(type);
    return t.kind == EcoTypeKind::Primitive && t.data.primitive.prim_kind == k;
}

}  // namespace

bool bracketsPayload(uint32_t payload) {
    if (!tg::valid(payload)) return false;
    const EcoBuiltin b = tg::builtinOf(payload);
    return b == EcoBuiltin::Maybe || b == EcoBuiltin::JsonValue || isPrim(payload, EcoPrimKind::Unit);
}

uint32_t maybePayloadType(uint32_t id) {
    if (tg::typeArgCount(id) > 0) return tg::typeArg(id, 0);
    const EcoTypeInfo& t = tg::info(id);
    if (t.kind == EcoTypeKind::Nullable) return t.data.nullable.field_type_id;
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const EcoCtorInfo* c = tg::ctorAt(t, i);
        if (c && tg::ctorFieldCount(c) == 1) return tg::ctorFieldType(c, 0);
    }
    return tg::kNoType;
}

namespace {

/// Returns the node of `s`, whose type must be `Primitive`. An Int, Float or Char may be raw or in a box, as the kind
/// of `s` says.
Node primNode(const tg::Slot& s) {
    Node n;
    switch (tg::info(s.type).data.primitive.prim_kind) {
    case EcoPrimKind::Int:
        n.kind = NodeKind::Int;
        n.integer = s.kind == 1 ? static_cast<i64>(s.bits)
                                : static_cast<ElmInt*>(Allocator::resolveFast(hpFromBits(s.bits)))->value;
        return n;
    case EcoPrimKind::Float: {
        f64 f;
        if (s.kind == 2) std::memcpy(&f, &s.bits, sizeof f);
        else f = static_cast<ElmFloat*>(Allocator::resolveFast(hpFromBits(s.bits)))->value;
        if (std::isnan(f)) return scalarNull();
        n.kind = NodeKind::Float;
        n.number = f;
        return n;
    }
    case EcoPrimKind::Char: {
        uint32_t c = s.kind == 3 ? static_cast<uint32_t>(s.bits & 0xFFFFFFFFu)
                                 : static_cast<ElmChar*>(Allocator::resolveFast(hpFromBits(s.bits)))->value;
        return scalarString(Str::ofCodePoint(c));
    }
    case EcoPrimKind::Bool:
        n.kind = NodeKind::Bool;
        n.boolean = alloc::boolValue(hpFromBits(s.bits));
        return n;
    case EcoPrimKind::String:
        return scalarString(Str::ofWord(s.bits));
    case EcoPrimKind::Unit:
        return scalarNull();
    }
    return scalarNull();
}

}  // namespace

Node nodeOfWord(uint64_t w) {
    const Custom* c = nullptr;
    Node n;
    switch (classify(w, &c)) {
    case Kind::Null: return scalarNull();
    case Kind::Bool:
        n.kind = NodeKind::Bool;
        n.boolean = alloc::boolValue(hpFromBits(w));
        return n;
    case Kind::Int:
        n.kind = NodeKind::Int;
        n.integer = intOf(w);
        return n;
    case Kind::Float:
        n.kind = NodeKind::Float;
        n.number = floatOf(w);
        return n;
    case Kind::String: return scalarString(Str::ofWord(w));
    case Kind::Array:
    case Kind::Object:
        n.src = Node::Src::Word;
        n.kind = c->ctor == kObject ? NodeKind::Object : NodeKind::Array;
        n.word = w;
        return n;
    case Kind::View: return nodeOfSlot(tg::Slot{hpBits(c->values[1].p), 0, static_cast<uint32_t>(c->values[0].i)});
    case Kind::Builder:
    case Kind::Other: break;
    }
    n.src = Node::Src::Word;
    n.kind = NodeKind::Other;
    n.word = w;
    return n;
}

Node nodeOfSlot(tg::Slot s) {
    for (;;) {
        if (!tg::valid(s.type)) return sentinel(s);
        if (tg::info(s.type).kind == EcoTypeKind::Primitive) return primNode(s);
        const EcoBuiltin b = tg::builtinOf(s.type);
        if (b == EcoBuiltin::JsonValue) return nodeOfWord(s.bits);
        const EcoTypeInfo& t = tg::info(s.type);
        if (t.kind == EcoTypeKind::Function || t.kind == EcoTypeKind::Polymorphic || b == EcoBuiltin::Dynamic ||
            b == EcoBuiltin::Witness || b == EcoBuiltin::Type || b == EcoBuiltin::Bytes || tg::isOpaque(s.type))
            return sentinel(s);
        const tg::View v = tg::view(s);
        switch (v.form) {
        case tg::Form::Prim: return primNode(v.slot);
        case tg::Form::List:
        case tg::Form::Array:
        case tg::Form::Tuple:
        case tg::Form::Set: return container(Node::Src::Typed, NodeKind::Array, v.slot);
        case tg::Form::Record: return container(Node::Src::Typed, NodeKind::Object, v.slot);
        case tg::Form::Dict:
            return container(Node::Src::Typed, isPrim(v.keyType, EcoPrimKind::String) ? NodeKind::Object : NodeKind::Array,
                             v.slot);
        case tg::Form::Ctor: {
            if (b != EcoBuiltin::Maybe) return container(Node::Src::Typed, NodeKind::Object, v.slot);
            const bool brackets = bracketsPayload(maybePayloadType(s.type));
            if (v.count == 0) {
                if (!brackets) return scalarNull();
                Node n = container(Node::Src::MaybeBox, NodeKind::Array, s);
                n.just = false;
                return n;
            }
            const tg::Slot payload = tg::child(v, 0);
            if (brackets) {
                Node n = container(Node::Src::MaybeBox, NodeKind::Array, s);
                n.just = true;
                n.slot2 = payload;
                return n;
            }
            s = payload;
            continue;
        }
        case tg::Form::Opaque:
        case tg::Form::Function:
        case tg::Form::Var:
        case tg::Form::Invalid: return sentinel(s);
        }
        return sentinel(s);
    }
}

// ---- Cursor -----------------------------------------------------------------------------------------------

Cursor::Cursor(const Node& n) : n_(n) {
    switch (n.src) {
    case Node::Src::Word: {
        if (n.kind != NodeKind::Array && n.kind != NodeKind::Object) return;
        const Custom* c = static_cast<const Custom*>(Allocator::resolveFast(hpFromBits(n.word)));
        if (c->ctor == kObject) {
            keys_ = objectKeys(c);
            values_ = objectValues(c);
            count_ = arrayLength(keys_);
        } else {
            values_ = c;
            count_ = arrayLength(c);
        }
        return;
    }
    case Node::Src::Typed:
        v_ = tg::view(n.slot);
        switch (v_.form) {
        case tg::Form::List: list_.emplace(v_); return;
        case tg::Form::Array: array_.emplace(v_); return;
        case tg::Form::Set: dict_.emplace(v_); return;
        case tg::Form::Dict:
            dict_.emplace(v_);
            stringKeys_ = n.kind == NodeKind::Object;
            return;
        case tg::Form::Tuple:
        case tg::Form::Record: count_ = v_.count; return;
        case tg::Form::Ctor: count_ = v_.count > 0 ? 2 : 1; return;
        default: return;
        }
    case Node::Src::CtorContents:
        v_ = tg::view(n.slot);
        count_ = v_.count;
        return;
    case Node::Src::MaybeBox: count_ = n.just ? 1 : 0; return;
    case Node::Src::DictPair: count_ = 2; return;
    case Node::Src::Sentinel: count_ = 1; return;
    case Node::Src::Scalar: return;
    }
}

bool Cursor::next(Str* key, Node* value) {
    switch (n_.src) {
    case Node::Src::Word:
        if (i_ >= count_) return false;
        if (keys_ && key) *key = Str::ofWord(arrayAt(keys_, i_));
        *value = nodeOfWord(arrayAt(values_, i_));
        ++i_;
        return true;
    case Node::Src::Typed: {
        tg::Slot s, t;
        switch (v_.form) {
        case tg::Form::List:
            if (!list_->next(s)) return false;
            *value = nodeOfSlot(s);
            return true;
        case tg::Form::Array:
            if (!array_->next(s)) return false;
            *value = nodeOfSlot(s);
            return true;
        case tg::Form::Set:
            if (!dict_->next(s, t)) return false;
            *value = nodeOfSlot(s);
            return true;
        case tg::Form::Dict:
            if (!dict_->next(s, t)) return false;
            if (stringKeys_) {
                if (key) *key = Str::ofWord(s.bits);
                *value = nodeOfSlot(t);
            } else {
                Node p = container(Node::Src::DictPair, NodeKind::Array, s);
                p.slot2 = t;
                *value = p;
            }
            return true;
        case tg::Form::Tuple:
            if (i_ >= count_) return false;
            *value = nodeOfSlot(tg::child(v_, i_++));
            return true;
        case tg::Form::Record:
            if (i_ >= count_) return false;
            if (key) *key = Str::ofUtf8(tg::childName(v_, i_));
            *value = nodeOfSlot(tg::child(v_, i_++));
            return true;
        case tg::Form::Ctor:
            if (i_ >= count_) return false;
            if (i_ == 0) {
                if (key) *key = Str::ofUtf8("tag");
                *value = scalarString(Str::ofUtf8(v_.ctorName));
            } else {
                if (key) *key = Str::ofUtf8("contents");
                *value = v_.count == 1 ? nodeOfSlot(tg::child(v_, 0))
                                       : container(Node::Src::CtorContents, NodeKind::Array, n_.slot);
            }
            ++i_;
            return true;
        default: return false;
        }
    }
    case Node::Src::CtorContents:
        if (i_ >= count_) return false;
        *value = nodeOfSlot(tg::child(v_, i_++));
        return true;
    case Node::Src::MaybeBox:
        if (i_ >= count_) return false;
        ++i_;
        *value = nodeOfSlot(n_.slot2);
        return true;
    case Node::Src::DictPair:
        if (i_ >= count_) return false;
        *value = nodeOfSlot(i_++ == 0 ? n_.slot : n_.slot2);
        return true;
    case Node::Src::Sentinel:
        if (i_ >= count_) return false;
        ++i_;
        if (key) *key = Str::ofUtf8("$eco");
        *value = scalarString(Str::ofUtf8(sentinelText(n_.slot.type)));
        return true;
    case Node::Src::Scalar: return false;
    }
    return false;
}

// ---- Equality ---------------------------------------------------------------------------------------------

bool equal(uint64_t a, uint64_t b, bool (*other)(uint64_t, uint64_t)) {
    std::vector<std::pair<Node, Node>> todo;
    std::vector<std::pair<Str, Node>> mx, my;
    std::vector<uint32_t> ox, oy;
    todo.emplace_back(nodeOfWord(a), nodeOfWord(b));
    while (!todo.empty()) {
        auto [x, y] = todo.back();
        todo.pop_back();
        if (x.src == Node::Src::Word && y.src == Node::Src::Word && x.word == y.word) continue;
        const bool numX = x.kind == NodeKind::Int || x.kind == NodeKind::Float;
        const bool numY = y.kind == NodeKind::Int || y.kind == NodeKind::Float;
        if (numX && numY) {
            if (!numbersEqual(x.kind == NodeKind::Int, x.integer, x.number, y.kind == NodeKind::Int, y.integer,
                              y.number))
                return false;
            continue;
        }
        if (x.kind == NodeKind::Other || y.kind == NodeKind::Other) {
            if (x.kind != y.kind || !other(x.word, y.word)) return false;
            continue;
        }
        if (x.kind != y.kind) return false;
        switch (x.kind) {
        case NodeKind::Null: break;
        case NodeKind::Bool:
            if (x.boolean != y.boolean) return false;
            break;
        case NodeKind::String:
            if (!strEqual(x.str, y.str)) return false;
            break;
        case NodeKind::Array: {
            Cursor cx(x), cy(y);
            Node vx, vy;
            for (;;) {
                const bool hx = cx.next(nullptr, &vx), hy = cy.next(nullptr, &vy);
                if (hx != hy) return false;
                if (!hx) break;
                todo.emplace_back(vx, vy);
            }
            break;
        }
        case NodeKind::Object: {
            mx.clear();
            my.clear();
            Cursor cx(x), cy(y);
            Str k;
            Node v;
            while (cx.next(&k, &v)) mx.emplace_back(k, v);
            while (cy.next(&k, &v)) my.emplace_back(k, v);
            if (mx.size() != my.size()) return false;
            const size_t n = mx.size();
            size_t same = 0;
            while (same < n && strEqual(mx[same].first, my[same].first)) ++same;
            if (same == n) {
                for (size_t i = 0; i < n; ++i) todo.emplace_back(mx[i].second, my[i].second);
                break;
            }
            ox.resize(n);
            oy.resize(n);
            for (size_t i = 0; i < n; ++i) ox[i] = oy[i] = static_cast<uint32_t>(i);
            std::sort(ox.begin(), ox.end(), [&](uint32_t p, uint32_t q) { return strCompare(mx[p].first, mx[q].first) < 0; });
            std::sort(oy.begin(), oy.end(), [&](uint32_t p, uint32_t q) { return strCompare(my[p].first, my[q].first) < 0; });
            for (size_t i = 0; i < n; ++i) {
                if (!strEqual(mx[ox[i]].first, my[oy[i]].first)) return false;
                todo.emplace_back(mx[ox[i]].second, my[oy[i]].second);
            }
            break;
        }
        default: return false;
        }
    }
    return true;
}

// ---- Building Values from nodes ---------------------------------------------------------------------------

namespace {

/// Returns the String that holds `s`: the word itself for the form `Word`, and otherwise one made from the text or
/// code point. It may collect.
HPointer stringOf(const Str& s) {
    switch (s.form) {
    case Str::Form::Word: return hpFromBits(s.word);
    case Str::Form::CodePoint: return StringOps::fromChar(s.cp);
    case Str::Form::Utf8: return alloc::allocStringFromUTF8(std::string(s.utf8, s.len));
    }
    return alloc::emptyString();
}

/// Returns the sentinel for the type `type` as a plain object. A GC point.
HPointer sentinelObject(uint32_t type) {
    alloc::RootedSlots s(4);
    s.push(alloc::allocStringFromUTF8(sentinelText(type)));
    s.push(alloc::allocStringFromUTF8("$eco"));
    return buildObjectForm(s, 0, 1);
}

/// Returns the array or object node `n` as a plain form whose children are the Values that `materialize` gives. The
/// members of an object are in the order JavaScript lists them. A GC point.
HPointer materializeLevel(const Node& n);

/// Returns the Value of `n`, as `valueOf` does.
HPointer materialize(const Node& n) {
    switch (n.src) {
    case Node::Src::Word: return hpFromBits(n.word);
    case Node::Src::Typed:
    case Node::Src::MaybeBox: return makeView(n.slot.type, hpFromBits(n.slot.bits));
    case Node::Src::Sentinel: return sentinelObject(n.slot.type);
    case Node::Src::CtorContents:
    case Node::Src::DictPair: return materializeLevel(n);
    case Node::Src::Scalar: break;
    }
    switch (n.kind) {
    case NodeKind::Null: return hpFromBits(nullWord());
    case NodeKind::Bool: return n.boolean ? alloc::elmTrue() : alloc::elmFalse();
    case NodeKind::Int: return makeInt(n.integer);
    case NodeKind::Float: return makeFloat(n.number);
    case NodeKind::String: return stringOf(n.str);
    default: return hpFromBits(nullWord());
    }
}

/// A child that a cursor has returned, with what is needed to bring it up to date after a GC point: the places of its
/// heap words in a rooted buffer.
struct Saved {
    Str key;
    Node node;
    // The indices in the buffer of the words of `key`, `node.word`, `node.slot` and `node.slot2`. `SIZE_MAX` means that
    // the word is not in the buffer, because it is absent or cannot go stale.
    size_t rKey = SIZE_MAX, rWord = SIZE_MAX, rSlot = SIZE_MAX, rSlot2 = SIZE_MAX;
};

/// Appends the word `w`, which must be current, to `roots`, and returns its index there.
size_t rootWord(alloc::RootedSlots& roots, uint64_t w) {
    roots.push(hpFromBits(w));
    return roots.size() - 1;
}

// The children are all read, and their words rooted, before anything is allocated on the Elm heap, because the cursor
// would not survive a GC point. Each child is then brought up to date just before it is used.
HPointer materializeLevel(const Node& n) {
    std::vector<Saved> kids;
    alloc::RootedSlots roots(16);
    {
        Cursor c(n);
        Saved s;
        while (c.next(&s.key, &s.node)) {
            s.rKey = s.rWord = s.rSlot = s.rSlot2 = SIZE_MAX;
            if (s.key.form == Str::Form::Word && s.key.word != 0) s.rKey = rootWord(roots, s.key.word);
            if (s.node.word != 0 && !isConstantBits(s.node.word)) s.rWord = rootWord(roots, s.node.word);
            if (s.node.src != Node::Src::Scalar && s.node.src != Node::Src::Word) {
                if (s.node.slot.kind == 0) s.rSlot = rootWord(roots, s.node.slot.bits);
                if (s.node.slot2.kind == 0) s.rSlot2 = rootWord(roots, s.node.slot2.bits);
            }
            kids.push_back(s);
            s = Saved{};
        }
    }
    const bool object = n.kind == NodeKind::Object;
    const size_t m = kids.size();
    alloc::RootedSlots out(2 * m + 2);
    auto refresh = [&](Saved& s) {
        if (s.rKey != SIZE_MAX) s.key.word = hpBits(roots[s.rKey]);
        if (s.rWord != SIZE_MAX) {
            s.node.word = hpBits(roots[s.rWord]);
            if (s.node.str.form == Str::Form::Word) s.node.str.word = s.node.word;
        }
        if (s.rSlot != SIZE_MAX) s.node.slot.bits = hpBits(roots[s.rSlot]);
        if (s.rSlot2 != SIZE_MAX) s.node.slot2.bits = hpBits(roots[s.rSlot2]);
    };
    for (Saved& s : kids) {
        refresh(s);
        out.push(materialize(s.node));
    }
    if (!object) return buildArrayForm(out, 0, m);
    for (Saved& s : kids) {
        refresh(s);
        out.push(stringOf(s.key));
    }
    // The members are in the cursor's order so far. JavaScript's differs only if a key is an array index, as a Dict's
    // may be. No key is present twice, so each has an id of its own.
    std::vector<uint64_t> index(m);
    std::vector<uint32_t> ids(m), keyFrom, valueFrom;
    bool anyIndex = false;
    for (size_t i = 0; i < m; ++i) {
        ids[i] = static_cast<uint32_t>(i);
        uint64_t ix;
        index[i] = stringArrayIndex(hpBits(out[m + i]), ix) ? ix : kNoIndex;
        anyIndex |= index[i] != kNoIndex;
    }
    if (anyIndex && jsMemberOrder(ids.data(), index.data(), m, keyFrom, valueFrom)) {
        std::vector<HPointer> tmp(2 * m);
        for (size_t i = 0; i < 2 * m; ++i) tmp[i] = out[i];
        for (size_t j = 0; j < m; ++j) {
            out[j] = tmp[valueFrom[j]];
            out[m + j] = tmp[m + keyFrom[j]];
        }
    }
    return buildObjectForm(out, 0, m);
}

}  // namespace

HPointer valueOf(const Node& n) { return materialize(n); }

/// Returns whether `s` can be made a JSON view at once: true only if `nodeOfSlot` would give a `Typed` node with the
/// slot `s` itself.
///
/// It is a shortcut past the general path for Lists, tuples and records, and makes the same tests of their shape as
/// `tg::view`. False means that the general path must decide.
static bool viewsAtOnce(const tg::Slot& s) {
    if (!tg::valid(s.type)) return false;
    const EcoTypeInfo& t = tg::info(s.type);
    if (t.kind != EcoTypeKind::List && t.kind != EcoTypeKind::Tuple && t.kind != EcoTypeKind::Record) return false;
    if (tg::builtinOf(s.type) != EcoBuiltin::None || tg::isOpaque(s.type)) return false;
    if (t.kind == EcoTypeKind::List) return true;
    if (t.kind == EcoTypeKind::Record && isConstantBits(s.bits)) return true;  // The empty record.
    if (s.kind != 0 || s.bits == 0 || isConstantBits(s.bits)) return false;
    const u32 tag = getHeader(Allocator::resolveFast(hpFromBits(s.bits)))->tag;
    if (t.kind == EcoTypeKind::Record) return tag == Tag_Record;
    const u32 arity = t.data.tuple.arity;
    return (tag == Tag_Tuple2 && arity == 2) || (tag == Tag_Tuple3 && arity == 3);
}

HPointer fromTyped(tg::Slot s) {
    if (viewsAtOnce(s)) return makeView(s.type, hpFromBits(s.bits));
    const Node n = nodeOfSlot(s);
    return materialize(n);
}

HPointer expandView(uint64_t viewWord) {
    const Node n = nodeOfWord(viewWord);
    if (n.src == Node::Src::Word) return hpFromBits(n.word);
    return materializeLevel(n);
}

}  // namespace json
}  // namespace Elm
