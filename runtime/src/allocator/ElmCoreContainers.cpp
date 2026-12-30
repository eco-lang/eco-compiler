#include "ElmCoreContainers.hpp"

namespace Elm {
namespace alloc {

namespace {

/// Returns the address of the object that the boxed word `u.p` refers to, or null if the word is a constant or the null
/// word. For a String or a List, a constant is the empty one. The address is good until the next GC point.
const void* objOf(Unboxable u) {
    uint64_t bits = hpBits(u.p);
    if (bits == 0 || isConstantBits(bits)) return nullptr;
    return Allocator::resolveFast(u.p);
}

/// Returns the value of the Int `u`, which is raw unless its slot kind `k` is 0. A boxed one must be a heap object.
i64 intOf(Unboxable u, u8 k) { return k ? u.i : static_cast<const ElmInt*>(objOf(u))->value; }
/// Returns the value of the Float `u`, with the slot kind `k` and the requirement of `intOf`.
f64 floatOf(Unboxable u, u8 k) { return k ? u.f : static_cast<const ElmFloat*>(objOf(u))->value; }
/// Returns the code point of the Char `u`, with the slot kind `k` and the requirement of `intOf`.
u32 charOf(Unboxable u, u8 k) { return k ? static_cast<u32>(u.c) : static_cast<const ElmChar*>(objOf(u))->value; }

/// Returns -1, 0 or 1 as `a` is below, equal to or above `b`.
int sign(i64 a, i64 b) { return a < b ? -1 : (a > b ? 1 : 0); }

/// Returns -1, 0 or 1 as `a` is below, equal to or above `b` in the order Elm's `compare` gives Floats: NaN equals NaN
/// and is above every number, and -0 equals +0.
int compareFloatTotal(double a, double b) {
    if (a < b) return -1;
    if (a > b) return 1;
    if (a == b) return 0;
    const bool aNaN = a != a;
    const bool bNaN = b != b;
    return aNaN == bNaN ? 0 : (aNaN ? 1 : -1);
}

/// Returns slot `i` of the tuple object `t`, and sets `kind` to its slot kind. `t` must be a Tuple2 or Tuple3, and `i`
/// less than its number of slots.
Unboxable tupleSlot(const void* t, uint32_t i, u8& kind) {
    const Header* h = static_cast<const Header*>(t);
    kind = static_cast<u8>(tupleFieldKind(h->unboxed, i));
    if (h->tag == Tag_Tuple2) {
        const Tuple2* t2 = static_cast<const Tuple2*>(t);
        return i == 0 ? t2->a : t2->b;
    }
    const Tuple3* t3 = static_cast<const Tuple3*>(t);
    return i == 0 ? t3->a : (i == 1 ? t3->b : t3->c);
}

}  // namespace

int compareComparable(Unboxable a, u8 ka, Unboxable b, u8 kb, uint32_t typeId) {
    if (!tg::valid(typeId)) return 0;
    const EcoTypeInfo& t = tg::info(typeId);
    switch (t.kind) {
    case EcoTypeKind::Primitive:
        switch (t.data.primitive.prim_kind) {
        case EcoPrimKind::Int: return sign(intOf(a, ka), intOf(b, kb));
        case EcoPrimKind::Float: return compareFloatTotal(floatOf(a, ka), floatOf(b, kb));
        case EcoPrimKind::Char: return sign(charOf(a, ka), charOf(b, kb));
        case EcoPrimKind::String: {
            int c = StringOps::compare(const_cast<void*>(objOf(a)), const_cast<void*>(objOf(b)));
            return c < 0 ? -1 : (c > 0 ? 1 : 0);
        }
        default: return 0;
        }
    case EcoTypeKind::List: {
        const uint32_t elem = t.data.list.elem_type_id;
        ListCursor ca(a.p), cb(b.p);
        while (!ca.done() && !cb.done()) {
            int c = compareComparable(ca.current(), ca.currentKind(), cb.current(), cb.currentKind(), elem);
            if (c != 0) return c;
            ca.next();
            cb.next();
        }
        return ca.done() ? (cb.done() ? 0 : -1) : 1;
    }
    case EcoTypeKind::Tuple: {
        const void* ta = objOf(a);
        const void* tb = objOf(b);
        if (!ta || !tb) return 0;
        for (uint32_t i = 0; i < t.data.tuple.arity; ++i) {
            u8 ki, kj;
            Unboxable x = tupleSlot(ta, i, ki);
            Unboxable y = tupleSlot(tb, i, kj);
            int c = compareComparable(x, ki, y, kj, tg::fieldType(t.data.tuple.first_field + i));
            if (c != 0) return c;
        }
        return 0;
    }
    default:
        return 0;
    }
}

}  // namespace alloc
}  // namespace Elm
