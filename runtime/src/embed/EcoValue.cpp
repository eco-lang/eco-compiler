// How cursors are read. A `Rep` has a fixed 64 bytes, too few for a `json::Node`, so a JSON cursor keeps only the parts
// of its node that `nodeOf` reads. `repOfNode` takes a node apart, and `nodeOf` makes one from the parts for each read.
// A typed cursor holds a whole slot instead.
//
// The reads work on raw addresses into the heap. That is sound because nothing here allocates on the Elm heap, so once
// `readable` has accepted a cursor nothing moves until the read is done. `valueStringSegments` calls the host in the
// middle of a read, and has direct-builder calls, which could collect, refused there.

#include "EcoValue.hpp"
#include "../allocator/DynamicBuilder.hpp"

#include "../allocator/Allocator.hpp"
#include "../allocator/DynamicHeap.hpp"
#include "../allocator/HeapHelpers.hpp"
#include "../allocator/StringOps.hpp"
#include "../allocator/ThreadLocalHeap.hpp"
#include "../platform/PortRuntime.hpp"
#include "../../include/eco/eco_embed.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace Elm::embedapi {

// ===================================================================================================
// Deliveries, epochs, statuses
// ===================================================================================================

namespace {
/// The id of the delivery the thread is in, or 0.
thread_local uint64_t t_delivery = 0;
/// The thread's last value status, a `Status`.
thread_local int t_status = 0;
/// The last delivery id given out, on any thread.
std::atomic<uint64_t> g_deliverySeq{0};
}  // namespace

uint64_t currentDelivery() { return t_delivery; }

DeliveryScope::DeliveryScope() : saved_(t_delivery) {
    if (t_delivery == 0) t_delivery = g_deliverySeq.fetch_add(1, std::memory_order_relaxed) + 1;
}

DeliveryScope::~DeliveryScope() { t_delivery = saved_; }

namespace {
/// The thread's innermost delivery frame, or null. Not owned.
thread_local DeliveryFrame* t_frame = nullptr;
}  // namespace

DeliveryFrame::DeliveryFrame(eco_port* p, tg::Slot payload) : port(p), table(8), outer(t_frame) {
    Unboxable u;
    std::memcpy(&u, &payload.bits, sizeof u);
    table.push(u, static_cast<u8>(payload.kind));
    types.push_back(payload.type);
    t_frame = this;
}

DeliveryFrame::~DeliveryFrame() {
    expireBuilders();
    t_frame = outer;
}

void DeliveryFrame::expireBuilders() {
    for (eco_builder* b : builders) expireDirect(b);
    builders.clear();
}

DeliveryFrame* currentFrame() { return t_frame; }

uint64_t currentEpoch() {
    Allocator& a = Allocator::instance();
    ThreadLocalHeap* h = a.getCurrentThreadHeap();
    if (h == nullptr) return 0;
    return (a.heapGeneration() << 48) | (h->gcEpoch() & ((uint64_t(1) << 48) - 1));
}

std::string& lastErrorText() { return Platform::PortRuntime::lastError(); }

void setStatus(Status s, const char* what) {
    t_status = s;
    if (s != Ok && what) lastErrorText() = what;
}

int lastStatus() { return t_status; }

Rep borrowed(tg::Slot s) {
    Rep r;
    r.bits = s.bits;
    r.kind = s.kind;
    r.type = s.type;
    r.epoch = currentEpoch();
    r.delivery = currentDelivery();
    return r;
}

Rep owned(snapshot::Snapshot* owner, tg::Slot s) {
    Rep r;
    r.bits = s.bits;
    r.kind = s.kind;
    r.type = s.type;
    r.owner = owner;
    return r;
}

Status validity(const Rep& r) {
    if (r.owner != nullptr) return Ok;
    if (r.delivery == 0 || r.delivery != t_delivery) return Expired;
    if (r.epoch != currentEpoch()) return Stale;
    return Ok;
}

namespace {

/// Returns the error text for the failure `s`, a string literal, or null for `Ok`, `Nothing` and any other value.
const char* statusText(Status s) {
    switch (s) {
        case Expired: return "eco: the value's delivery has ended, or this is not the eco thread";
        case Stale: return "eco: a collection has run since this value was read; take it again";
        case NotPinnable: return "eco: a synthetic Json.Value node cannot be kept on its own";
        case WrongKind: return "eco: the value is not of the kind read";
        case NoSuchField: return "eco: no such field or constructor";
        case OutOfRange: return "eco: index out of range";
        case NotInCallback: return "eco: only inside a delivery";
        default: return nullptr;
    }
}

/// Returns whether `r` may be read now. If not, sets the last status and error text to say why.
bool readable(const Rep& r) {
    const Status s = validity(r);
    if (s != Ok) {
        setStatus(s, statusText(s));
        return false;
    }
    return true;
}

/// Sets the last status to `s`, with its error text, and returns false.
bool fail(Status s) {
    setStatus(s, statusText(s));
    return false;
}

/// Returns the slot a cursor is at. Only a typed cursor, or a JSON one of a source that has a slot, has a real one.
tg::Slot slotOf(const Rep& r) { return tg::Slot{r.bits, r.kind, r.type}; }

/// Returns a typed cursor at `s`, a part of the value at `parent`. It takes its owner, epoch and delivery from
/// `parent`, so the two are valid for equally long.
Rep child(const Rep& parent, tg::Slot s) {
    Rep r = parent;
    r.bits = s.bits;
    r.kind = s.kind;
    r.type = s.type;
    r.mode = Typed;
    r.src = r.nodeKind = r.just = r.strForm = r.boolean = 0;
    r.bits2 = 0;
    r.kind2 = 0;
    r.type2 = tg::kNoType;
    return r;
}

/// Returns the object the heap word `bits` refers to, or null for an embedded constant or the null word. The word may
/// carry a constructor index or the view bit. The pointer is stale after the next collection, unless the object is in
/// a snapshot or another space that does not move.
void* objOf(uint64_t bits) {
    HPointer hp = hpFromBits(bits);
    if (hp.ptr_ind != 0 || hp.ptr == 0) return nullptr;
    return Allocator::resolveFast(hp);
}

// ---- JSON nodes ----

/// Returns whether `r` is read as JSON: a JSON cursor, or a typed one whose type is `Json.Value`.
bool isJson(const Rep& r) {
    return r.mode == JsonNode || (tg::valid(r.type) && tg::builtinOf(r.type) == EcoBuiltin::JsonValue);
}

/// Returns the node that `r` stands for, made from what the cursor keeps. `isJson(r)` must hold. The node is stale
/// after the next collection.
///
/// For a cursor that `repOfNode` made, it stands for the same JSON as the node given there, with one exception. A Maybe
/// that was inside a `Hash.Hashed` is read as a plain Maybe, not as the object with a `"tag"` that the first node was.
json::Node nodeOf(const Rep& r) {
    using Src = json::Node::Src;
    if (r.mode == Typed) return json::nodeOfWord(r.bits);
    json::Node n;
    n.src = static_cast<Src>(r.src);
    n.kind = static_cast<json::NodeKind>(r.nodeKind);
    switch (n.src) {
        case Src::Word: return json::nodeOfWord(r.bits);
        case Src::Typed: return json::nodeOfSlot(slotOf(r));
        case Src::Scalar:
            switch (n.kind) {
                case json::NodeKind::Bool: n.boolean = r.boolean != 0; break;
                case json::NodeKind::Int: n.integer = static_cast<i64>(r.bits); break;
                case json::NodeKind::Float: std::memcpy(&n.number, &r.bits, sizeof(double)); break;
                case json::NodeKind::String: {
                    const auto form = static_cast<json::Str::Form>(r.strForm);
                    if (form == json::Str::Form::Word) {
                        n.str = json::Str::ofWord(r.bits);
                        n.word = r.bits;
                    } else if (form == json::Str::Form::Utf8) {
                        n.str = json::Str::ofUtf8(reinterpret_cast<const char*>(r.bits));
                    } else {
                        n.str = json::Str::ofCodePoint(static_cast<uint32_t>(r.bits));
                    }
                    break;
                }
                default: break;
            }
            return n;
        default:
            n.slot = slotOf(r);
            n.slot2 = tg::Slot{r.bits2, r.kind2, r.type2};
            n.just = r.just != 0;
            return n;
    }
}

/// Returns a JSON cursor at the node `n`, a part of the value at `parent`, with the parts of `n` that `nodeOf` reads.
/// The two cursors are valid for equally long.
///
/// A UTF-8 string is kept by its address alone, so its text must end with a NUL, and the cursor is good only while the
/// text is.
Rep repOfNode(const json::Node& n, const Rep& parent) {
    using Src = json::Node::Src;
    Rep r = parent;
    r.mode = JsonNode;
    r.src = static_cast<uint8_t>(n.src);
    r.nodeKind = static_cast<uint8_t>(n.kind);
    r.just = n.just ? 1 : 0;
    r.strForm = r.boolean = 0;
    r.bits2 = 0;
    r.kind2 = 0;
    r.type2 = tg::kNoType;
    r.kind = 0;
    r.type = tg::kNoType;
    switch (n.src) {
        case Src::Word: r.bits = n.word; break;
        case Src::Typed:
            r.bits = n.slot.bits;
            r.kind = n.slot.kind;
            r.type = n.slot.type;
            break;
        case Src::Scalar:
            r.bits = 0;
            switch (n.kind) {
                case json::NodeKind::Bool: r.boolean = n.boolean ? 1 : 0; break;
                case json::NodeKind::Int: r.bits = static_cast<uint64_t>(n.integer); break;
                case json::NodeKind::Float: std::memcpy(&r.bits, &n.number, sizeof(double)); break;
                case json::NodeKind::String:
                    r.strForm = static_cast<uint8_t>(n.str.form);
                    if (n.str.form == json::Str::Form::Word) {
                        r.bits = n.str.word;
                    } else if (n.str.form == json::Str::Form::Utf8) {
                        r.bits = reinterpret_cast<uint64_t>(n.str.utf8);
                    } else {
                        r.bits = n.str.cp;
                    }
                    break;
                default: break;
            }
            break;
        default:
            r.bits = n.slot.bits;
            r.kind = n.slot.kind;
            r.type = n.slot.type;
            r.bits2 = n.slot2.bits;
            r.kind2 = n.slot2.kind;
            r.type2 = n.slot2.type;
            break;
    }
    return r;
}

/// Returns a cursor at the key `key` of a member of the JSON object at `parent`, which reads as a JSON string.
Rep repOfKey(const json::Str& key, const Rep& parent) {
    json::Node n;
    n.src = json::Node::Src::Scalar;
    n.kind = json::NodeKind::String;
    n.str = key;
    if (key.form == json::Str::Form::Word) n.word = key.word;
    return repOfNode(n, parent);
}

/// Returns the `ECO_JSON_*` kind for `k`, or 0 for `Other`.
int jsonKindOf(json::NodeKind k) {
    switch (k) {
        case json::NodeKind::Null: return ECO_JSON_NULL;
        case json::NodeKind::Bool: return ECO_JSON_BOOL;
        case json::NodeKind::Int: return ECO_JSON_INT;
        case json::NodeKind::Float: return ECO_JSON_FLOAT;
        case json::NodeKind::String: return ECO_JSON_STRING;
        case json::NodeKind::Array: return ECO_JSON_ARRAY;
        case json::NodeKind::Object: return ECO_JSON_OBJECT;
        default: return 0;
    }
}

// ---- Typed values ----

/// Returns the `ECO_*` kind of `type`, which must be a valid Primitive type.
int primKind(uint32_t type) {
    switch (tg::info(type).data.primitive.prim_kind) {
        case EcoPrimKind::Int: return ECO_INT;
        case EcoPrimKind::Float: return ECO_FLOAT;
        case EcoPrimKind::Char: return ECO_CHAR;
        case EcoPrimKind::Bool: return ECO_BOOL;
        case EcoPrimKind::String: return ECO_STRING;
        case EcoPrimKind::Unit: return ECO_UNIT;
    }
    return ECO_OPAQUE;
}

}  // namespace

int typeKind(uint32_t t) {
    if (!tg::valid(t)) return 0;
    const EcoTypeInfo& ti = tg::info(t);
    switch (ti.kind) {
        case EcoTypeKind::Primitive: return primKind(t);
        case EcoTypeKind::List: return ECO_LIST;
        case EcoTypeKind::Tuple: return ECO_TUPLE;
        case EcoTypeKind::Record: return ECO_RECORD;
        case EcoTypeKind::Function:
        case EcoTypeKind::Polymorphic: return ECO_OPAQUE;
        default: break;
    }
    switch (tg::builtinOf(t)) {
        case EcoBuiltin::Maybe: return ECO_MAYBE;
        case EcoBuiltin::Dict: return ECO_DICT;
        case EcoBuiltin::Set: return ECO_SET;
        case EcoBuiltin::Array: return ECO_ARRAY;
        case EcoBuiltin::JsonValue: return ECO_JSON;
        case EcoBuiltin::Dynamic: return ECO_DYNAMIC;
        case EcoBuiltin::Bytes: return ECO_BYTES;
        case EcoBuiltin::Witness:
        case EcoBuiltin::Type: return ECO_OPAQUE;
        default: break;
    }
    if (tg::isOpaque(t)) return ECO_OPAQUE;
    return ECO_CUSTOM;
}

namespace {

/// Returns the `ECO_*` kind of the value at `r`, which is `ECO_JSON` for every JSON cursor.
int kindOf(const Rep& r) {
    if (r.mode == JsonNode) return ECO_JSON;
    return typeKind(r.type);
}

/// Sets `out` to the Int or JSON integer at `r` and returns true, or fails with `WrongKind`. The Int may be raw or in a
/// box. `r` must be readable.
bool readInt(const Rep& r, int64_t& out) {
    if (isJson(r)) {
        json::Node n = nodeOf(r);
        if (n.kind != json::NodeKind::Int) return fail(WrongKind);
        out = n.integer;
        return true;
    }
    if (typeKind(r.type) != ECO_INT) return fail(WrongKind);
    if (r.kind == 1) {
        out = static_cast<int64_t>(r.bits);
        return true;
    }
    const void* o = objOf(r.bits);
    if (!o || getHeader(const_cast<void*>(o))->tag != Tag_Int) return fail(WrongKind);
    out = static_cast<const ElmInt*>(o)->value;
    return true;
}

/// Sets `out` to the Float or JSON number at `r` and returns true, or fails with `WrongKind`. The Float may be raw or
/// in a box, and a JSON integer is converted. `r` must be readable.
bool readFloat(const Rep& r, double& out) {
    if (isJson(r)) {
        json::Node n = nodeOf(r);
        if (n.kind == json::NodeKind::Float) {
            out = n.number;
        } else if (n.kind == json::NodeKind::Int) {
            out = static_cast<double>(n.integer);
        } else {
            return fail(WrongKind);
        }
        return true;
    }
    if (typeKind(r.type) != ECO_FLOAT) return fail(WrongKind);
    if (r.kind == 2) {
        std::memcpy(&out, &r.bits, sizeof(double));
        return true;
    }
    const void* o = objOf(r.bits);
    if (!o || getHeader(const_cast<void*>(o))->tag != Tag_Float) return fail(WrongKind);
    out = static_cast<const ElmFloat*>(o)->value;
    return true;
}

/// Calls `cb(units, n, encoding)` for each run of the string `s`, in order, until it returns false. An empty string
/// gives no calls.
///
/// `encoding` is an `ECO_ENC_*` value, and `n` counts units of it. `units` is valid only during the call. `cb` must not
/// collect, because the rest of the walk goes through raw addresses. After a false the remaining runs are still walked,
/// but not passed on.
template <class F>
void forEachStrSegment(const json::Str& s, F&& cb) {
    if (s.form == json::Str::Form::Utf8) {
        if (s.len) cb(static_cast<const void*>(s.utf8), s.len, ECO_ENC_UTF8);
        return;
    }
    if (s.form == json::Str::Form::CodePoint) {
        u16 buf[2];
        size_t n = 1;
        if (s.cp >= 0x10000) {
            buf[0] = static_cast<u16>(0xD800 + ((s.cp - 0x10000) >> 10));
            buf[1] = static_cast<u16>(0xDC00 + ((s.cp - 0x10000) & 0x3FF));
            n = 2;
        } else {
            buf[0] = static_cast<u16>(s.cp);
        }
        cb(static_cast<const void*>(buf), n, ECO_ENC_UTF16);
        return;
    }
    void* obj = objOf(s.word);
    if (!obj) return;   // the empty String
    bool go = true;
    StringOps::forEachSegmentEx(
        obj,
        [&](const u16* p, u32 n) {
            if (go) go = cb(static_cast<const void*>(p), n, ECO_ENC_UTF16);
        },
        [&](const u8* p, u32 n) {
            if (go) go = cb(static_cast<const void*>(p), n, ECO_ENC_ASCII);
        });
}

/// Sets `out` to the String or JSON string at `r` and returns true, or fails with `WrongKind`. `r` must be readable.
bool strOf(const Rep& r, json::Str& out) {
    if (isJson(r)) {
        json::Node n = nodeOf(r);
        if (n.kind != json::NodeKind::String) return fail(WrongKind);
        out = n.str;
        return true;
    }
    if (typeKind(r.type) != ECO_STRING) return fail(WrongKind);
    out = json::Str::ofWord(r.bits);
    return true;
}

/// Calls `w(char)` with each byte of the UTF-8 encoding of the code point `cp`, in order.
template <class W>
void putUtf8(uint32_t cp, W&& w) {
    if (cp < 0x80) {
        w(char(cp));
    } else if (cp < 0x800) {
        w(char(0xC0 | (cp >> 6)));
        w(char(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        w(char(0xE0 | (cp >> 12)));
        w(char(0x80 | ((cp >> 6) & 0x3F)));
        w(char(0x80 | (cp & 0x3F)));
    } else {
        w(char(0xF0 | (cp >> 18)));
        w(char(0x80 | ((cp >> 12) & 0x3F)));
        w(char(0x80 | ((cp >> 6) & 0x3F)));
        w(char(0x80 | (cp & 0x3F)));
    }
}

// ---- Children ----

/// Sets `out` to element `i` of the elm/core Array whose word is `container`, with the type `elemType`, and returns
/// true. Returns false, setting no status, if `i` is past the end or the objects do not have the shape of an Array.
///
/// An Array is a constructor of four fields: length, shift, tree and tail. The last elements are in the tail. The
/// others are in a tree of up to 32-way nodes, and each level is indexed by five bits of `i`, the top one by those from
/// bit `shift` up. A node has one field, the array of its children.
bool arrayAt(uint64_t container, uint32_t elemType, uint32_t i, tg::Slot& out) {
    const auto* c = static_cast<const Custom*>(objOf(container));
    if (!c || c->header.size != 4) return false;
    const i64 length = c->values[0].i;
    const i64 shift0 = c->values[1].i;
    if (i >= static_cast<uint64_t>(length)) return false;
    const auto* tail = static_cast<const ElmArray*>(objOf(static_cast<uint64_t>(c->values[3].i)));
    const i64 tailLen = tail ? tail->length : 0;
    const ElmArray* arr = nullptr;
    uint32_t at = 0;
    if (static_cast<i64>(i) >= length - tailLen) {
        arr = tail;
        at = static_cast<uint32_t>(i - (length - tailLen));
    } else {
        const auto* node = static_cast<const ElmArray*>(objOf(static_cast<uint64_t>(c->values[2].i)));
        i64 shift = shift0;
        for (;;) {
            if (!node) return false;
            const uint32_t idx = static_cast<uint32_t>((static_cast<uint64_t>(i) >> shift) & 31);
            if (idx >= node->length) return false;
            const auto* n = static_cast<const Custom*>(objOf(static_cast<uint64_t>(node->elements[idx].i)));
            if (!n || n->header.size != 1) return false;
            const auto* inner = static_cast<const ElmArray*>(objOf(static_cast<uint64_t>(n->values[0].i)));
            if (n->ctor != 0) {   // `Leaf`: `inner` holds elements
                arr = inner;
                at = i & 31;
                break;
            }
            node = inner;   // `SubTree`: `inner` holds nodes
            shift -= 5;
        }
    }
    if (!arr || at >= arr->length) return false;
    out.bits = static_cast<uint64_t>(arr->elements[at].i);
    out.kind = arr->header.unboxed & 0x3;
    out.type = elemType;
    return true;
}

}  // namespace

// ===================================================================================================
// The read API
// ===================================================================================================

int valueKind(const Rep& r) {
    if (!readable(r)) return 0;
    setStatus(Ok);
    return kindOf(r);
}

int valueJsonKind(const Rep& r) {
    if (!readable(r)) return 0;
    if (!isJson(r)) {
        fail(WrongKind);
        return 0;
    }
    setStatus(Ok);
    return jsonKindOf(nodeOf(r).kind);
}

uint32_t valueType(const Rep& r) {
    if (!readable(r)) return tg::kNoType;
    setStatus(Ok);
    return r.mode == JsonNode ? tg::kNoType : r.type;
}

int64_t valueInt(const Rep& r) {
    int64_t v = 0;
    if (readable(r) && readInt(r, v)) setStatus(Ok);
    return v;
}

double valueFloat(const Rep& r) {
    double v = 0;
    if (readable(r) && readFloat(r, v)) setStatus(Ok);
    return v;
}

uint32_t valueChar(const Rep& r) {
    if (!readable(r)) return 0;
    if (r.mode == JsonNode || typeKind(r.type) != ECO_CHAR) {
        fail(WrongKind);
        return 0;
    }
    setStatus(Ok);
    if (r.kind == 3) return static_cast<uint32_t>(r.bits);
    const void* o = objOf(r.bits);
    if (!o || getHeader(const_cast<void*>(o))->tag != Tag_Char) {
        fail(WrongKind);
        return 0;
    }
    return static_cast<const ElmChar*>(o)->value;
}

int valueBool(const Rep& r) {
    if (!readable(r)) return 0;
    if (isJson(r)) {
        json::Node n = nodeOf(r);
        if (n.kind != json::NodeKind::Bool) {
            fail(WrongKind);
            return 0;
        }
        setStatus(Ok);
        return n.boolean ? 1 : 0;
    }
    if (typeKind(r.type) != ECO_BOOL) {
        fail(WrongKind);
        return 0;
    }
    setStatus(Ok);
    return r.bits == hpBits(alloc::elmTrue()) ? 1 : 0;
}

int valueStringSegments(const Rep& r, eco_segment_fn seg, void* user) {
    json::Str s;
    if (!readable(r) || !strOf(r, s)) return lastStatus();
    setStatus(Ok);
    // The host reads the string in place, so a direct-builder call from inside `seg`, which could collect, is refused.
    HostFillScope reading;
    forEachStrSegment(s, [&](const void* p, size_t n, int enc) { return seg(p, n, enc, user) == 0; });
    return Ok;
}

size_t valueStringUtf8(const Rep& r, char* out, size_t cap) {
    json::Str s;
    if (!readable(r) || !strOf(r, s)) {
        if (out && cap) out[0] = 0;
        return 0;
    }
    setStatus(Ok);
    size_t len = 0;
    auto put = [&](char c) {
        if (out && len + 1 < cap) out[len] = c;
        ++len;
    };
    uint32_t high = 0;   // a high surrogate waiting for its low half
    forEachStrSegment(s, [&](const void* p, size_t n, int enc) {
        if (enc == ECO_ENC_UTF16) {
            const u16* u = static_cast<const u16*>(p);
            for (size_t i = 0; i < n; ++i) {
                const uint32_t c = u[i];
                if (high) {
                    if (c >= 0xDC00 && c < 0xE000) {
                        putUtf8(0x10000 + ((high - 0xD800) << 10) + (c - 0xDC00), put);
                        high = 0;
                        continue;
                    }
                    putUtf8(0xFFFD, put);
                    high = 0;
                }
                if (c >= 0xD800 && c < 0xDC00) {
                    high = c;
                } else if (c >= 0xDC00 && c < 0xE000) {
                    putUtf8(0xFFFD, put);
                } else {
                    putUtf8(c, put);
                }
            }
        } else {
            if (high) {
                putUtf8(0xFFFD, put);
                high = 0;
            }
            const char* b = static_cast<const char*>(p);
            for (size_t i = 0; i < n; ++i) put(b[i]);
        }
        return true;
    });
    if (high) putUtf8(0xFFFD, put);
    if (out && cap) out[std::min(len, cap - 1)] = 0;
    return len;
}

size_t valueStringLength(const Rep& r) {
    json::Str s;
    if (!readable(r) || !strOf(r, s)) return 0;
    setStatus(Ok);
    size_t len = 0;
    forEachStrSegment(s, [&](const void* p, size_t n, int enc) {
        if (enc != ECO_ENC_UTF8) {
            len += n;
        } else {
            const unsigned char* b = static_cast<const unsigned char*>(p);
            for (size_t i = 0; i < n; ++i) {
                if ((b[i] & 0xC0) != 0x80) len += (b[i] >= 0xF0) ? 2 : 1;
            }
        }
        return true;
    });
    return len;
}

void valueBytes(const Rep& r, const uint8_t** data, size_t* len) {
    *data = nullptr;
    *len = 0;
    if (!readable(r)) return;
    if (r.mode == JsonNode || typeKind(r.type) != ECO_BYTES) {
        fail(WrongKind);
        return;
    }
    setStatus(Ok);
    void* o = objOf(r.bits);
    if (!o) return;   // the empty Bytes
    alloc::ByteBufferView v = alloc::byteBufferView(o);
    *data = v.length ? v.data : nullptr;
    *len = v.length;
}

uint32_t valueCount(const Rep& r) {
    if (!readable(r)) return 0;
    if (isJson(r)) {
        json::Node n = nodeOf(r);
        if (n.kind != json::NodeKind::Array && n.kind != json::NodeKind::Object) {
            fail(WrongKind);
            return 0;
        }
        json::Cursor c(n);
        uint32_t count = 0;
        json::Str k;
        json::Node v;
        while (c.next(&k, &v)) ++count;
        setStatus(Ok);
        return count;
    }
    tg::View v = tg::view(slotOf(r));
    uint32_t count = 0;
    switch (v.form) {
        case tg::Form::Tuple:
        case tg::Form::Record:
        case tg::Form::Ctor: count = v.count; break;
        case tg::Form::List: {
            tg::ListCursor c(v);
            tg::Slot e;
            while (c.next(e)) ++count;
            break;
        }
        case tg::Form::Array: {
            const auto* c = static_cast<const Custom*>(objOf(v.container));
            count = c ? static_cast<uint32_t>(c->values[0].i) : 0;
            break;
        }
        case tg::Form::Dict:
        case tg::Form::Set: {
            tg::DictCursor c(v);
            tg::Slot k, val;
            while (c.next(k, val)) ++count;
            break;
        }
        default: fail(WrongKind); return 0;
    }
    setStatus(Ok);
    return count;
}

int valueAt(const Rep& r, uint32_t i, Rep& out) {
    if (!readable(r)) return lastStatus();
    if (isJson(r)) {
        json::Node n = nodeOf(r);
        if (n.kind != json::NodeKind::Array && n.kind != json::NodeKind::Object) return fail(WrongKind), WrongKind;
        json::Cursor c(n);
        json::Str k;
        json::Node v;
        for (uint32_t at = 0; c.next(&k, &v); ++at) {
            if (at == i) {
                out = repOfNode(v, r);
                setStatus(Ok);
                return Ok;
            }
        }
        fail(OutOfRange);
        return OutOfRange;
    }
    tg::View v = tg::view(slotOf(r));
    switch (v.form) {
        case tg::Form::Tuple:
        case tg::Form::Record:
        case tg::Form::Ctor:
            if (i >= v.count) return fail(OutOfRange), OutOfRange;
            out = child(r, tg::child(v, i));
            break;
        case tg::Form::Array: {
            tg::Slot s;
            if (!arrayAt(v.container, v.elemType, i, s)) return fail(OutOfRange), OutOfRange;
            out = child(r, s);
            break;
        }
        case tg::Form::List: {
            tg::ListCursor c(v);
            tg::Slot e;
            uint32_t at = 0;
            bool found = false;
            while (c.next(e)) {
                if (at++ == i) {
                    found = true;
                    break;
                }
            }
            if (!found) return fail(OutOfRange), OutOfRange;
            out = child(r, e);
            break;
        }
        default: return fail(WrongKind), WrongKind;
    }
    setStatus(Ok);
    return Ok;
}

int valueField(const Rep& r, const char* name, size_t len, Rep& out) {
    if (!readable(r)) return lastStatus();
    const std::string want(name ? name : "", name ? len : 0);
    if (isJson(r)) {
        json::Node n = nodeOf(r);
        if (n.kind != json::NodeKind::Object) return fail(WrongKind), WrongKind;
        const json::Str key = json::Str::ofUtf8(want.c_str());
        json::Cursor c(n);
        json::Str k;
        json::Node v;
        while (c.next(&k, &v)) {
            if (json::strEqual(k, key)) {
                out = repOfNode(v, r);
                setStatus(Ok);
                return Ok;
            }
        }
        return fail(NoSuchField), NoSuchField;
    }
    tg::View v = tg::view(slotOf(r));
    if (v.form != tg::Form::Record) return fail(WrongKind), WrongKind;
    // A record's children are in the order of their names, so a binary search finds one.
    uint32_t lo = 0, hi = v.count;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        const char* nm = tg::childName(v, mid);
        const int c = std::strcmp(nm ? nm : "", want.c_str());
        if (c == 0) {
            out = child(r, tg::child(v, mid));
            setStatus(Ok);
            return Ok;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return fail(NoSuchField), NoSuchField;
}

const char* valueCtorName(const Rep& r) {
    if (!readable(r)) return nullptr;
    if (r.mode == JsonNode) return fail(WrongKind), nullptr;
    tg::View v = tg::view(slotOf(r));
    if (v.form != tg::Form::Ctor) return fail(WrongKind), nullptr;
    setStatus(Ok);
    return v.ctorName;
}

uint32_t ctorIndexByName(uint32_t t, const char* name);

uint32_t valueCtorIndex(const Rep& r) {
    const char* nm = valueCtorName(r);
    if (!nm) return 0xFFFFFFFFu;
    return ctorIndexByName(r.type, nm);
}

int valueJust(const Rep& r, Rep& out) {
    if (!readable(r)) return lastStatus();
    if (r.mode == JsonNode || typeKind(r.type) != ECO_MAYBE) return fail(WrongKind), WrongKind;
    tg::View v = tg::view(slotOf(r));
    if (v.form != tg::Form::Ctor) return fail(WrongKind), WrongKind;
    if (v.count == 0) {
        setStatus(Nothing);
        return Nothing;
    }
    out = child(r, tg::child(v, 0));
    setStatus(Ok);
    return Ok;
}

int valueDynamic(const Rep& r, Rep& out) {
    if (!readable(r)) return lastStatus();
    if (r.mode == JsonNode || typeKind(r.type) != ECO_DYNAMIC) return fail(WrongKind), WrongKind;
    const auto* c = static_cast<const Custom*>(objOf(r.bits));
    if (!c || !dyn::isDynamic(c)) return fail(WrongKind), WrongKind;
    // Field 0 is the payload's type id. Field 1 is the payload, which a Dynamic keeps in its own kind, so an Int, Float
    // or Char is raw.
    out = child(r, tg::Slot{static_cast<uint64_t>(c->values[1].i), customSlotKind(c, 1),
                            static_cast<uint32_t>(c->values[0].i)});
    setStatus(Ok);
    return Ok;
}

// ---- Iterators ----

}  // namespace Elm::embedapi

/// A walk over the children of one value, which `iterNew` makes and `iterNext` moves.
///
/// Exactly one of the four cursors is set. They hold raw heap addresses that nothing roots. That is safe because
/// `iterNext` first checks that `parent` is still valid, which for a borrowed one means that no collection has begun
/// since. For an owned parent, the snapshot must outlive the walk.
struct eco_iter {
    Elm::embedapi::Rep parent;                  ///< The cursor the walk was made from.
    Elm::tg::View view;                         ///< What `parent` is, if it is not read as JSON.
    std::optional<Elm::tg::ListCursor> list;
    std::optional<Elm::tg::ArrayCursor> array;
    std::optional<Elm::tg::DictCursor> dict;    ///< For a Dict or a Set.
    std::optional<Elm::json::Cursor> json;
    bool set = false;                           ///< Whether `dict` walks a Set, which has no values to give.
};

namespace Elm::embedapi {

eco_iter* iterNew(const Rep& r) {
    if (!readable(r)) return nullptr;
    auto it = std::make_unique<eco_iter>();
    it->parent = r;
    if (isJson(r)) {
        json::Node n = nodeOf(r);
        if (n.kind != json::NodeKind::Array && n.kind != json::NodeKind::Object) return fail(WrongKind), nullptr;
        it->json.emplace(n);
    } else {
        it->view = tg::view(slotOf(r));
        switch (it->view.form) {
            case tg::Form::List: it->list.emplace(it->view); break;
            case tg::Form::Array: it->array.emplace(it->view); break;
            case tg::Form::Dict: it->dict.emplace(it->view); break;
            case tg::Form::Set:
                it->dict.emplace(it->view);
                it->set = true;
                break;
            default: return fail(WrongKind), nullptr;
        }
    }
    setStatus(Ok);
    return it.release();
}

int iterNext(eco_iter* it, Rep* elem, Rep* val) {
    if (!it) return -WrongKind;
    if (!readable(it->parent)) return -lastStatus();
    setStatus(Ok);
    if (it->json) {
        json::Str k;
        json::Node v;
        if (!it->json->next(&k, &v)) return 0;
        const bool object = nodeOf(it->parent).kind == json::NodeKind::Object;
        if (object) {
            if (elem) *elem = repOfKey(k, it->parent);
            if (val) *val = repOfNode(v, it->parent);
        } else if (elem) {
            *elem = repOfNode(v, it->parent);
        }
        return 1;
    }
    tg::Slot s;
    if (it->list) {
        if (!it->list->next(s)) return 0;
    } else if (it->array) {
        if (!it->array->next(s)) return 0;
    } else {
        tg::Slot v;
        if (!it->dict->next(s, v)) return 0;
        if (!it->set && val) *val = child(it->parent, v);
    }
    if (elem) *elem = child(it->parent, s);
    return 1;
}

void iterFree(eco_iter* it) { delete it; }

// ---- Owned values ----

eco_owned_value* retain(const Rep& r) {
    if (!readable(r)) return nullptr;
    tg::Slot root = slotOf(r);
    bool jsonWord = false;
    if (r.mode == JsonNode) {
        if (static_cast<json::Node::Src>(r.src) != json::Node::Src::Word) {
            fail(NotPinnable);
            return nullptr;
        }
        root = tg::Slot{r.bits, 0, tg::kNoType};
        jsonWord = true;
    }
    if (r.owner && r.owner->root.bits == root.bits && r.owner->root.kind == root.kind &&
        r.owner->root.type == root.type && r.owner->jsonWord == jsonWord) {
        snapshot::ref(r.owner);
        setStatus(Ok);
        return reinterpret_cast<eco_owned_value*>(r.owner);
    }
    std::string err;
    snapshot::Snapshot* s = snapshot::retain(root, &err);
    if (!s) {
        lastErrorText() = "eco: " + err;
        t_status = WrongKind;
        return nullptr;
    }
    s->jsonWord = jsonWord;
    setStatus(Ok);
    return reinterpret_cast<eco_owned_value*>(s);
}

Rep rootOf(const snapshot::Snapshot* s) {
    Rep r = owned(const_cast<snapshot::Snapshot*>(s), s->root);
    if (s->jsonWord) {
        r.mode = JsonNode;
        r.src = static_cast<uint8_t>(json::Node::Src::Word);
        r.nodeKind = static_cast<uint8_t>(json::nodeOfWord(s->root.bits).kind);
    }
    return r;
}

// ===================================================================================================
// Types
// ===================================================================================================

namespace {

/// A count of constructors. Nothing uses it.
struct Ctors {
    uint32_t count = 0;
};

/// Sets `nullFirst` to whether the constructor without fields of the Nullable type `ti` is numbered 0, before the one
/// with a field. Always returns true.
///
/// The graph does not list the constructors of such a type in order, and only its null word can tell which is first. A
/// null-cons word (bit 20 of `null_name`) holds the constructor's index in bits 21-30, so the order is known. Any other
/// null word says nothing about it, and the order is then taken to be that of Maybe: `Just`, `Nothing`.
bool nullableOrder(const EcoTypeInfo& ti, bool& nullFirst) {
    const uint32_t nn = ti.data.nullable.null_name;
    nullFirst = false;
    if (nn & (1u << 20)) nullFirst = ((nn >> 21) & 0x3FF) == 0;
    return true;
}

}  // namespace

uint32_t typeCtorCount(uint32_t t) {
    if (!tg::valid(t)) return 0;
    const EcoTypeInfo& ti = tg::info(t);
    switch (ti.kind) {
        case EcoTypeKind::Custom:
        case EcoTypeKind::Wrapper:
        case EcoTypeKind::Tagged: return ti.data.custom.ctor_count;
        case EcoTypeKind::Nullable: return 2;
        default: return 0;
    }
}

const char* typeCtorName(uint32_t t, uint32_t c) {
    if (c >= typeCtorCount(t)) return nullptr;
    const EcoTypeInfo& ti = tg::info(t);
    if (ti.kind == EcoTypeKind::Nullable) {
        bool nullFirst;
        nullableOrder(ti, nullFirst);
        const bool isNull = (c == 0) == nullFirst;
        return isNull ? tg::string(ti.data.nullable.null_name & 0xFFFFFu) : tg::string(ti.data.nullable.value_name);
    }
    return tg::ctorName(tg::ctorAt(ti, c));
}

uint32_t typeCtorArity(uint32_t t, uint32_t c) {
    if (c >= typeCtorCount(t)) return 0;
    const EcoTypeInfo& ti = tg::info(t);
    if (ti.kind == EcoTypeKind::Nullable) {
        bool nullFirst;
        nullableOrder(ti, nullFirst);
        return ((c == 0) == nullFirst) ? 0 : 1;
    }
    return tg::ctorFieldCount(tg::ctorAt(ti, c));
}

uint32_t typeCtorArg(uint32_t t, uint32_t c, uint32_t i) {
    if (i >= typeCtorArity(t, c)) return tg::kNoType;
    const EcoTypeInfo& ti = tg::info(t);
    if (ti.kind == EcoTypeKind::Nullable) return ti.data.nullable.field_type_id;
    return tg::ctorFieldType(tg::ctorAt(ti, c), i);
}

uint32_t ctorIndexByName(uint32_t t, const char* name) {
    const uint32_t n = typeCtorCount(t);
    for (uint32_t c = 0; c < n; ++c) {
        const char* nm = typeCtorName(t, c);
        if (nm && name && std::strcmp(nm, name) == 0) return c;
    }
    return 0xFFFFFFFFu;
}

uint32_t typeFieldCount(uint32_t t) {
    if (!tg::valid(t) || tg::info(t).kind != EcoTypeKind::Record) return 0;
    return tg::info(t).data.record.field_count;
}

const char* typeFieldName(uint32_t t, uint32_t i) {
    if (i >= typeFieldCount(t)) return nullptr;
    return tg::fieldName(tg::info(t).data.record.first_field + tg::recordSlotInNameOrder(t, i));
}

uint32_t typeField(uint32_t t, uint32_t i) {
    if (i >= typeFieldCount(t)) return tg::kNoType;
    return tg::fieldType(tg::info(t).data.record.first_field + tg::recordSlotInNameOrder(t, i));
}

uint32_t typeFieldIndex(uint32_t t, const char* name, size_t len) {
    const uint32_t n = typeFieldCount(t);
    const std::string want(name ? name : "", name ? len : 0);
    for (uint32_t i = 0; i < n; ++i) {
        const char* nm = typeFieldName(t, i);
        if (nm && want == nm) return i;
    }
    return 0xFFFFFFFFu;
}

uint32_t typeArgCount(uint32_t t) {
    if (!tg::valid(t)) return 0;
    const EcoTypeInfo& ti = tg::info(t);
    if (ti.kind == EcoTypeKind::List) return 1;
    if (ti.kind == EcoTypeKind::Tuple) return ti.data.tuple.arity;
    return tg::typeArgCount(t);
}

uint32_t typeArg(uint32_t t, uint32_t i) {
    if (i >= typeArgCount(t)) return tg::kNoType;
    const EcoTypeInfo& ti = tg::info(t);
    if (ti.kind == EcoTypeKind::List) return ti.data.list.elem_type_id;
    if (ti.kind == EcoTypeKind::Tuple) return tg::fieldType(ti.data.tuple.first_field + i);
    return tg::typeArg(t, i);
}

std::string typePrint(uint32_t t) {
    std::string out;
    if (tg::valid(t)) tg::appendTypeName(t, out);
    return out;
}

uint32_t typeLookup(const char* printed, size_t len) {
    // `mu` guards the other two. `emplace` keeps the first of several types that print the same.
    static std::mutex mu;
    static const EcoTypeGraph* cachedFor = nullptr;
    static std::unordered_map<std::string, uint32_t> byName;
    const EcoTypeGraph* g = tg::graph();
    if (!g || !printed) return tg::kNoType;
    std::lock_guard<std::mutex> lock(mu);
    if (cachedFor != g) {
        byName.clear();
        for (uint32_t t = 0; t < g->type_count; ++t) byName.emplace(typePrint(t), t);
        cachedFor = g;
    }
    auto it = byName.find(std::string(printed, len));
    return it == byName.end() ? tg::kNoType : it->second;
}

// ===================================================================================================
// Test hook
// ===================================================================================================

void withBorrowedForTest(tg::Slot s, void (*fn)(const eco_value*, void*), void* user) {
    DeliveryScope delivery;
    NoCollectScope noCollect;
    Rep r = borrowed(s);
    fn(reinterpret_cast<const eco_value*>(&r), user);
}

// ===================================================================================================
// Inside a delivery: the payload and pins
// ===================================================================================================

namespace {
/// Returns a fresh borrowed, typed cursor at entry `i` of the handle table of `f`, which must have one.
Rep tableCursor(const DeliveryFrame& f, size_t i) {
    const Unboxable u = f.table.get(i);
    uint64_t bits;
    std::memcpy(&bits, &u, sizeof bits);
    return borrowed(tg::Slot{bits, f.table.kind(i), f.types[i]});
}
}  // namespace

int callbackPayload(Rep* out) {
    if (t_frame == nullptr || currentDelivery() == 0) {
        setStatus(NotInCallback, "eco: only inside a delivery");
        return NotInCallback;
    }
    *out = tableCursor(*t_frame, 0);
    setStatus(Ok);
    return Ok;
}

int pin(const Rep& v, uint32_t* handle) {
    if (t_frame == nullptr || currentDelivery() == 0) {
        setStatus(NotInCallback, "eco: only inside a delivery");
        return NotInCallback;
    }
    if (v.owner != nullptr) {
        setStatus(NotPinnable, "eco: an owned value needs no pin");
        return NotPinnable;
    }
    if (const Status st = validity(v); st != Ok) {
        setStatus(st, st == Stale ? "eco: a collection has run since this value was read; take it again"
                                  : "eco: the value's delivery has ended");
        return st;
    }
    uint64_t bits = v.bits;
    uint32_t kind = v.kind, type = v.type;
    if (v.mode == JsonNode) {
        // Only a node that is a word can be rooted: a plain array or object, or a word that is no JSON. The node of a
        // number or string holds the value itself, even if it was read from a box.
        if (static_cast<json::Node::Src>(v.src) != json::Node::Src::Word) {
            setStatus(NotPinnable, "eco: a synthetic Json.Value node cannot be kept on its own");
            return NotPinnable;
        }
        kind = 0;
        type = dyn::kJsonAny;
    }
    Unboxable u;
    std::memcpy(&u, &bits, sizeof u);
    t_frame->table.push(u, static_cast<u8>(kind));
    t_frame->types.push_back(type);
    *handle = static_cast<uint32_t>(t_frame->types.size() - 1);
    setStatus(Ok);
    return Ok;
}

int handleValue(uint32_t handle, Rep* out) {
    if (t_frame == nullptr || currentDelivery() == 0) {
        setStatus(NotInCallback, "eco: only inside a delivery");
        return NotInCallback;
    }
    if (handle >= t_frame->types.size()) {
        setStatus(OutOfRange, "eco: no such handle in this delivery");
        return OutOfRange;
    }
    *out = tableCursor(*t_frame, handle);
    if (t_frame->types[handle] == dyn::kJsonAny) {
        // The word was pinned from a JSON cursor, so the caller gets a JSON cursor back.
        *out = repOfNode(json::nodeOfWord(out->bits), *out);
    }
    setStatus(Ok);
    return Ok;
}

}  // namespace Elm::embedapi

/// The linkage of the C functions defined by `eco_value_api.inc`. It is weak here because the embedding library
/// (eco_embed.cpp) defines them again, strong. On Windows these are the only definitions.
#if defined(_WIN32)
#define ECO_API_LINKAGE
#else
#define ECO_API_LINKAGE __attribute__((weak))
#endif
#include "eco_value_api.inc"
