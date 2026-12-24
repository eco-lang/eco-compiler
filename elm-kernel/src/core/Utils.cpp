// How equality and ordering walk two values.
//
// Neither allocates on the Elm heap, so no object moves during a walk, and both work on raw addresses. `append` is the
// only function here with a GC point.
//
// Both go down mostly by recursion, and along the spine of a list by a loop. A spine of cells alone is walked directly.
// From the first `Tag_ConsChunk` view on, `alloc::ListCursor` takes over, because neither the kinds of nodes nor the
// places where chunks begin are part of a list's value. Equality walks the trees of two Dicts with stacks, and leaves
// Json.Values to `json::equal`, which keeps a list of its own.
//
// The types that `compare` works on nest only as deep as they are written, but `==` can meet a value of any depth.
// Equality therefore counts levels, and beyond 100 it puts most pairs of objects on a list instead of entering them
// (`EqDeferred`); `eqHelp` gives the exceptions. The values are equal only if the walk and every pair on that list say
// so.

#include "Utils.hpp"
#include "ExportHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include "allocator/JsonMapping.hpp"
#include "allocator/ValueHash.hpp"
#include "allocator/ListOps.hpp"
#include "SeqDict.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace Elm::Kernel::Utils {

/// A type id for Order. Nothing uses it.
constexpr u16 ORDER_TYPE_ID = 0;
/// The constructor index of LT. This and the next two are the declaration order of elm/core's `Order`, which compiled
/// code uses too.
constexpr u16 ORDER_LT = 0;
/// The constructor index of EQ.
constexpr u16 ORDER_EQ = 1;
/// The constructor index of GT.
constexpr u16 ORDER_GT = 2;

// Order's constructors have no fields, so each value is the null-cons word of its constructor index.
void initOrderSingletons() {}

uint64_t getOrderLT() { return nullConsWordFor(ORDER_LT); }
uint64_t getOrderEQ() { return nullConsWordFor(ORDER_EQ); }
uint64_t getOrderGT() { return nullConsWordFor(ORDER_GT); }

/// The constructor tag of `Dict.RBNode_elm_builtin`, a node of a Dict, by which equality recognises a Dict without
/// knowing the type. It is one of the reserved tags that `CTOR_RESERVED_MIN` lists.
///
/// It must equal `dictRBNode` in the compiler's `Compiler.IR.Runtime.CtorTag`; check-ctor-tags.sh compares the two. The
/// empty Dict needs no tag, because `RBEmpty_elm_builtin` has no fields and is an embedded constant.
constexpr u16 CTOR_DICT_RBNODE = 0xFFFF;

/// Returns whether `ctor` is the constructor tag of a Dict node.
static bool isDictCtor(u16 ctor) {
    return ctor == CTOR_DICT_RBNODE;
}

// ============================================================================
// Helper Functions
// ============================================================================

/// Returns the heap tag of the object at `obj`, or `Tag_Forward` if `obj` is null.
static Tag getTag(void* obj) {
    if (!obj) return Tag_Forward;
    Header* hdr = static_cast<Header*>(obj);
    return static_cast<Tag>(hdr->tag);
}

/// Returns the address of the object the word `p` refers to, or null if `p` is an embedded constant. The address is
/// valid until the next GC point.
static void* safeResolve(Allocator& allocator, HPointer p) {
    if (alloc::isConstant(p)) return nullptr;
    return Allocator::resolveFast(p);
}

bool unwrapHashedViews(uint64_t& a, uint64_t& b) {
    if (!isViewBits(a | b)) return true;
    // Whether either side is an `ElmHashed` that holds a raw Int, Float or Char.
    bool raw = false;
    // Returns the stored hash of the `Hash.Hashed` whose word is `w`, and replaces `w` by the word of its value. If the
    // value is raw it has no word, so `w` is left alone and `raw` is set.
    auto parts = [&raw](uint64_t& w) -> u32 {
        void* o = Allocator::resolveFast(hpFromBits(w));
        if (isViewBits(w)) {
            const uint64_t view = w;
            w = stripView(w);
            // `hashedViewHash` would do for every view. The filled slot of a `Custom` or `Record` is read here for
            // speed.
            if (hasHashSlot(static_cast<Header*>(o))) {
                const u32 v = __atomic_load_n(reinterpret_cast<u32*>(hashSlotPtr(o)), __ATOMIC_RELAXED);
                if (v != 0) return v;
            }
            return hashedViewHash(view);
        }
        ElmHashed* hd = static_cast<ElmHashed*>(o);
        if (hashedValueKind(hd) != 0) {
            raw = true;
            return hd->hash;
        }
        w = hpBits(hd->value.p);
        return hd->hash;
    };
    const bool sameHash = parts(a) == parts(b);
    return sameHash && !raw;
}

/// Decides whether two boxed slots, with the words `ap` and `bp`, are equal, as far as the words alone show it.
///
/// Returns 0 if they do, with the answer in `*eqResult`; `*aOut` and `*bOut` are not written. Returns 1 if two objects
/// remain to be compared, with their addresses in `*aOut` and `*bOut`, valid until the next GC point; `*eqResult` is
/// not written.
///
/// The words decide in these cases, tried in this order:
///   - One or both are `Hash.Hashed` views. Equal words are equal, and `unwrapHashedViews` may find the two unequal.
///     Otherwise the words of the two values take the place of `ap` and `bp` below.
///   - One or both are constants. They are equal if the words are. A constant and an object are equal only if the
///     constant is Empty, the object is a String of length 0, and both words have the same constructor index.
///   - The words have different constructor indexes (`WORD_TAG_MASK`). They are then unequal, even if they refer to one
///     object, as the words of `A s` and `B s` can.
static int resolveAndCompare(Allocator& allocator, HPointer ap, HPointer bp,
                              void** aOut, void** bOut, bool* eqResult) {
    if (__builtin_expect(isViewBits(hpBits(ap) | hpBits(bp)), 0)) {
        uint64_t aw = hpBits(ap), bw = hpBits(bp);
        if (aw == bw) { *eqResult = true; return 0; }
        if (!unwrapHashedViews(aw, bw)) { *eqResult = false; return 0; }
        ap = hpFromBits(aw);
        bp = hpFromBits(bw);
    }
    bool aConst = alloc::isConstant(ap);
    bool bConst = alloc::isConstant(bp);

    if (aConst || bConst) {
        union { HPointer hp; uint64_t val; } ua, ub;
        ua.hp = ap;
        ub.hp = bp;
        *eqResult = (ua.val == ub.val);
        if (!*eqResult && aConst != bConst) {
            HPointer c = aConst ? ap : bp;
            HPointer h = aConst ? bp : ap;
            // Empty is looked for under the constructor index, because the word of `A ""` can be Empty with the index
            // of `A` added. A spare word (`spareWordFor`), which stands for a constructor without fields, has the same
            // form, but the object's word would need the same index to be taken as equal to it.
            *eqResult = wordTag(hpBits(c)) == wordTag(hpBits(h)) &&
                        isExactEmptyBits(hpBits(c) & ~WORD_TAG_MASK) &&
                        alloc::isZeroLengthString(Allocator::resolveFast(h));
        }
        return 0;
    }

    if (wordTag(hpBits(ap)) != wordTag(hpBits(bp))) {
        *eqResult = false;
        return 0;
    }

    *aOut = Allocator::resolveFast(ap);
    *bOut = Allocator::resolveFast(bp);
    return 1;
}

/// The pairs of objects that equality met beyond its depth limit and has still to compare. The values are equal only if
/// each of these pairs is.
///
/// The addresses are not rooted, so a list is good only until the next GC point. `equal` keeps one for the length of a
/// call, which has none.
using EqDeferred = std::vector<std::pair<void*, void*>>;

/// Returns whether `a` and `b` are equal, by the rules and with the requirements of `equal`, as far as this call
/// decides it. A true result is final only if each pair the call added to `deferred` is equal too.
///
/// `depth` counts the boxed slots that `eqUnboxableSlot` entered on the way to `a` and `b`, from 0 for each pair that
/// `equal` starts on. The links inside a list, Dict or SeqDict are not counted. When `depth` is above 100, two
/// different objects with the same heap tag are added to `deferred` instead of being compared, unless they are Strings
/// or Bytes. Two list nodes of different kinds are walked at any depth.
static bool eqHelp(void* a, void* b, int depth, EqDeferred& deferred);
/// Returns what `eqHelp` does, for any pair. `eqHelp` handles most pairs of `Custom` objects itself and leaves the rest
/// to this.
[[gnu::noinline]] static bool eqHelpGeneral(void* a, void* b, int depth, EqDeferred& deferred);
/// Returns whether the Dicts whose root nodes are at `a` and `b` have equal entries in the same key order, whatever the
/// shapes and colours of their trees. `depth` and `deferred` are as for `eqHelp`.
///
/// Both must be `Custom` objects. One that is not a Dict node is taken as a Dict without entries.
static bool dictEq(void* a, void* b, int depth, EqDeferred& deferred);
/// Returns whether the SeqDicts `a` and `b` have equal entries in the same insertion order. `depth` and `deferred` are
/// as for `eqHelp`.
///
/// If the environment variable ECO_SEQDICT_VALIDATE was 1 at the first call, both are first checked with
/// `validateSeqDict`, and the process aborts with a message if either fails.
static bool seqDictEq(Custom* a, Custom* b, int depth, EqDeferred& deferred);

/// Returns whether the slots `a` and `b`, of kinds `aKind` and `bKind`, hold equal values. `depth` is the depth of the
/// objects the slots are in, and `depth` and `deferred` are otherwise as for `eqHelp`.
///
/// Two raw slots of one kind compare by value, Floats by IEEE `==`. Two boxed slots are equal if their words are, and
/// otherwise `resolveAndCompare` decides, or `eqHelp` one level deeper. A boxed slot and a raw one are equal if the
/// boxed one refers to an Int, Float or Char object of the raw one's type with an equal value, again by IEEE `==` for
/// Floats. Raw slots of different kinds are unequal.
static bool eqUnboxableSlot(Allocator& allocator,
                             Elm::Unboxable a, Elm::Unboxable b,
                             uint32_t aKind, uint32_t bKind, int depth, EqDeferred& deferred) {
    if (aKind == bKind) {
        switch (aKind) {
            case 1: return a.i == b.i;
            case 2: return a.f == b.f;
            case 3: return a.c == b.c;
            default: {
                // This agrees with `eqHelp`, for which an object equals itself: a boxed NaN in both slots is equal if
                // it is one object.
                if (hpBits(a.p) == hpBits(b.p)) return true;
                void* ao; void* bo; bool eq;
                if (resolveAndCompare(allocator, a.p, b.p, &ao, &bo, &eq) == 0) return eq;
                return eqHelp(ao, bo, depth + 1, deferred);
            }
        }
    }

    if (aKind == 0 || bKind == 0) {
        HPointer boxedHP = (aKind == 0) ? a.p : b.p;
        Elm::Unboxable prim = (aKind == 0) ? b : a;
        uint32_t primKind = (aKind == 0) ? bKind : aKind;
        void* boxedPtr = safeResolve(allocator, boxedHP);
        if (!boxedPtr) return false;
        Header* hdr = static_cast<Header*>(boxedPtr);
        if (hdr->tag == Tag_Int && primKind == 1) {
            return static_cast<ElmInt*>(boxedPtr)->value == prim.i;
        }
        if (hdr->tag == Tag_Float && primKind == 2) {
            return static_cast<ElmFloat*>(boxedPtr)->value == prim.f;
        }
        if (hdr->tag == Tag_Char && primKind == 3) {
            return static_cast<ElmChar*>(boxedPtr)->value == prim.c;
        }
    }

    return false;
}

/// Returns -1, 0 or 1 as Char `a` is below, equal to or above `b` in code-point order.
static int compareChar(u32 a, u32 b) {
    return a < b ? -1 : (a > b ? 1 : 0);
}

/// Returns the order of the raw slots `a` and `b` as -1, 0 or 1. Both must have the kind `kind`, which must be 1 (Int),
/// 2 (Float) or 3 (Char). Floats order by `compareFloat`.
static inline int compareUnboxedSlot(Elm::Unboxable a, Elm::Unboxable b, uint32_t kind) {
    switch (kind) {
        case 1:
            if (a.i == b.i) return 0;
            return a.i < b.i ? -1 : 1;
        case 2:
            return compareFloat(a.f, b.f);
        default:
            return compareChar(a.c, b.c);
    }
}

/// Returns the order of the slots `a` and `b`, both of kind `kind`, as `cmp3` gives it: only the sign means anything.
/// `cmpFn` is called for the order of two objects, with their addresses, and must have no GC point.
///
/// Raw slots order as `compareUnboxedSlot` orders them. Two equal constants give 0. A constant orders below an object,
/// except that Empty equals a String of length 0. Two different constants, or two heap words with different constructor
/// indexes, must not be passed. That is asserted, and without assertions the behaviour is undefined.
static int compareUnboxableSlot(Allocator& allocator,
                                 Elm::Unboxable a, Elm::Unboxable b, uint32_t kind,
                                 int (*cmpFn)(void*, void*)) {
    switch (kind) {
        case 1:
            if (a.i == b.i) return 0;
            return a.i < b.i ? -1 : 1;
        case 2:
            return compareFloat(a.f, b.f);
        case 3:
            return compareChar(a.c, b.c);
        default: {
            void* ao; void* bo; bool eq;
            if (resolveAndCompare(allocator, a.p, b.p, &ao, &bo, &eq) == 0) {
                if (eq) return 0;
                bool aConst = alloc::isConstant(a.p);
                bool bConst = alloc::isConstant(b.p);

                // In every String form `header.size` is the length in UTF-16 units.
                if (isExactEmptyBits(hpBits(a.p)) && !bConst) {
                    void* bo2 = Allocator::resolveFast(b.p);
                    if (alloc::isString(bo2)) {
                        return static_cast<Header*>(bo2)->size == 0 ? 0 : -1;
                    }
                }
                if (isExactEmptyBits(hpBits(b.p)) && !aConst) {
                    void* ao2 = Allocator::resolveFast(a.p);
                    if (alloc::isString(ao2)) {
                        return static_cast<Header*>(ao2)->size == 0 ? 0 : 1;
                    }
                }

                // The only constants of comparable types are `""` and `[]`, each the least value of its type.
                if (aConst && !bConst) return -1;
                if (!aConst && bConst) return 1;

                assert(false &&
                       "compareUnboxableSlot: cross-family constant comparison "
                       "is unreachable in well-typed Elm");
                __builtin_unreachable();
            }
            return cmpFn(ao, bo);
        }
    }
}

/// Returns whether the object at `p` is a node of a list's spine, a `Tag_Cons` cell or a `Tag_ConsChunk` view. It is
/// false if `p` is null.
static inline bool isListNode(void* p) {
    Tag t = getTag(p);
    return t == Tag_Cons || t == Tag_ConsChunk;
}

/// Returns the order of the slots `aSlot` and `bSlot`, of kinds `aKind` and `bKind`, as `cmp3` gives it: only the sign
/// means anything. `cmpFn` is as for `compareUnboxableSlot`, which handles two slots of one kind.
///
/// A boxed slot that refers to an Int, Float or Char object orders against a raw slot of the same type by value. No
/// other two kinds occur in values of one comparable type. For those, a constant orders above a raw slot, and any other
/// pair orders by the numbers of the kinds.
static int compareMixedSlot(Elm::Allocator& allocator,
                           Elm::Unboxable aSlot, uint32_t aKind,
                           Elm::Unboxable bSlot, uint32_t bKind,
                           int (*cmpFn)(void*, void*)) {
    if (aKind == bKind) {
        return compareUnboxableSlot(allocator, aSlot, bSlot, aKind, cmpFn);
    }
    if (aKind == 0 || bKind == 0) {
        HPointer boxedHP = (aKind == 0) ? aSlot.p : bSlot.p;
        Elm::Unboxable prim = (aKind == 0) ? bSlot : aSlot;
        uint32_t primKind = (aKind == 0) ? bKind : aKind;
        void* boxedPtr = safeResolve(allocator, boxedHP);
        if (!boxedPtr) return (aKind == 0) ? 1 : -1;
        Header* hdr = static_cast<Header*>(boxedPtr);
        if ((hdr->tag == Tag_Int && primKind == 1)
         || (hdr->tag == Tag_Float && primKind == 2)
         || (hdr->tag == Tag_Char && primKind == 3)) {
            int ord = 0;
            if (primKind == 1) {
                i64 bv = static_cast<ElmInt*>(boxedPtr)->value;
                i64 uv = prim.i;
                if (aKind == 0) { ord = (bv == uv) ? 0 : (bv < uv ? -1 : 1); }
                else             { ord = (uv == bv) ? 0 : (uv < bv ? -1 : 1); }
            } else if (primKind == 2) {
                f64 bv = static_cast<ElmFloat*>(boxedPtr)->value;
                f64 uv = prim.f;
                if (aKind == 0) { ord = compareFloat(bv, uv); }
                else             { ord = compareFloat(uv, bv); }
            } else {
                u32 bv = static_cast<ElmChar*>(boxedPtr)->value;
                u32 uv = prim.c;
                if (aKind == 0) { ord = compareChar(bv, uv); }
                else             { ord = compareChar(uv, bv); }
            }
            return ord;
        }
        return aKind < bKind ? -1 : 1;
    }
    return aKind < bKind ? -1 : 1;
}

/// Returns what `cmp3` does, with the same requirements.
static int cmp(void* a, void* b);

/// Returns the order of the lists whose first nodes are at `a` and `b`, with any mixture of nodes, as `cmp3` gives it.
/// Neither may be null.
static int cmpListHybrid(void* a, void* b) {
    auto& allocator = Allocator::instance();
    alloc::ListCursor ca(allocator.wrap(a));
    alloc::ListCursor cb(allocator.wrap(b));
    while (!ca.done() && !cb.done()) {
        int ord = compareMixedSlot(allocator, ca.current(), ca.currentKind(),
                                  cb.current(), cb.currentKind(), cmp);
        if (ord != 0) return ord;
        ca.next();
        cb.next();
    }
    if (!ca.done()) return 1;
    if (!cb.done()) return -1;
    return 0;
}

static int cmp(void* a, void* b) {
    if (!a && !b) return 0;
    if (!a) return alloc::isZeroLengthString(b) ? 0 : -1;
    if (!b) return alloc::isZeroLengthString(a) ? 0 : 1;

    Tag tagA = getTag(a);
    Tag tagB = getTag(b);

    // A short cut for two pairs of raw fields with the same kinds, such as the `( Char, Char )` keys of a Dict. The
    // general case below gives the same answer.
    if (tagA == Tag_Tuple2 && tagB == Tag_Tuple2) {
        u32 kinds = getHeader(a)->unboxed & 0xFU;
        u32 k0 = Elm::tupleFieldKind(kinds, 0);
        u32 k1 = Elm::tupleFieldKind(kinds, 1);
        if (k0 != 0 && k1 != 0 && (getHeader(b)->unboxed & 0xFU) == kinds) {
            Elm::Tuple2* atup = static_cast<Elm::Tuple2*>(a);
            Elm::Tuple2* btup = static_cast<Elm::Tuple2*>(b);
            int ord = compareUnboxedSlot(atup->a, btup->a, k0);
            if (ord != 0) return ord;
            return compareUnboxedSlot(atup->b, btup->b, k1);
        }
    }

    // Checked before the tags are compared, because the forms of a String have different tags.
    if (alloc::isString(a) && alloc::isString(b)) {
        return StringOps::compare(a, b);
    }

    // A cell and a chunk view have different tags but can begin equal lists.
    if (tagA != tagB) {
        if (isListNode(a) && isListNode(b)) {
            return cmpListHybrid(a, b);
        }
        return static_cast<int>(tagA) - static_cast<int>(tagB);
    }

    auto& allocator = Allocator::instance();

    switch (tagA) {
        case Tag_Int: {
            ElmInt* ai = static_cast<ElmInt*>(a);
            ElmInt* bi = static_cast<ElmInt*>(b);
            if (ai->value < bi->value) return -1;
            if (ai->value > bi->value) return 1;
            return 0;
        }

        case Tag_Float: {
            ElmFloat* af = static_cast<ElmFloat*>(a);
            ElmFloat* bf = static_cast<ElmFloat*>(b);
            return compareFloat(af->value, bf->value);
        }

        case Tag_Char: {
            // elm/core's JavaScript compares Chars as UTF-16 strings, which gives another order for one pair of ranges:
            // it puts code points above U+FFFF, whose first unit is a surrogate, below U+E000 to U+FFFF.
            ElmChar* ac = static_cast<ElmChar*>(a);
            ElmChar* bc = static_cast<ElmChar*>(b);
            return compareChar(ac->value, bc->value);
        }

        case Tag_String: {
            return StringOps::compare(a, b);
        }

        case Tag_Tuple2: {
            Elm::Tuple2* atup = static_cast<Elm::Tuple2*>(a);
            Elm::Tuple2* btup = static_cast<Elm::Tuple2*>(b);
            Header* ahdr = getHeader(a);
            Header* bhdr = getHeader(b);

            int ord = compareMixedSlot(allocator, atup->a, Elm::tupleFieldKind(ahdr->unboxed, 0),
                                       btup->a, Elm::tupleFieldKind(bhdr->unboxed, 0), cmp);
            if (ord != 0) return ord;
            return compareMixedSlot(allocator, atup->b, Elm::tupleFieldKind(ahdr->unboxed, 1),
                                    btup->b, Elm::tupleFieldKind(bhdr->unboxed, 1), cmp);
        }

        case Tag_Tuple3: {
            Elm::Tuple3* atup = static_cast<Elm::Tuple3*>(a);
            Elm::Tuple3* btup = static_cast<Elm::Tuple3*>(b);
            Header* ahdr = getHeader(a);
            Header* bhdr = getHeader(b);

            for (unsigned i = 0; i < 3; ++i) {
                uint32_t aKind = Elm::tupleFieldKind(ahdr->unboxed, i);
                uint32_t bKind = Elm::tupleFieldKind(bhdr->unboxed, i);
                Elm::Unboxable aSlot = (i == 0) ? atup->a : (i == 1) ? atup->b : atup->c;
                Elm::Unboxable bSlot = (i == 0) ? btup->a : (i == 1) ? btup->b : btup->c;
                int ord = compareMixedSlot(allocator, aSlot, aKind, bSlot, bKind, cmp);
                if (ord != 0 || i == 2) return ord;
            }
            return 0;
        }

        case Tag_Cons: {
            // When either spine reaches a chunk view, the cursor walk takes over the rest of both.
            Cons* ax = static_cast<Cons*>(a);
            Cons* bx = static_cast<Cons*>(b);

            while (ax && bx) {
                Header* ahdr = getHeader(ax);
                Header* bhdr = getHeader(bx);
                if (ahdr->tag != Tag_Cons || bhdr->tag != Tag_Cons) {
                    return cmpListHybrid(ax, bx);
                }

                int ord = compareMixedSlot(
                    allocator, ax->head,
                    Elm::tupleFieldKind(ahdr->unboxed, 0), bx->head,
                    Elm::tupleFieldKind(bhdr->unboxed, 0), cmp);
                if (ord != 0) return ord;

                ax = alloc::isNil(ax->tail)
                         ? nullptr
                         : static_cast<Cons*>(safeResolve(allocator, ax->tail));
                bx = alloc::isNil(bx->tail)
                         ? nullptr
                         : static_cast<Cons*>(safeResolve(allocator, bx->tail));
            }

            if (ax != nullptr) return 1;
            if (bx != nullptr) return -1;
            return 0;
        }

        case Tag_ConsChunk:
            return cmpListHybrid(a, b);

        default:
            // No other type is comparable.
            return 0;
    }
}

// ============================================================================
// Comparison Operations
// ============================================================================

HPointer compare(void* a, void* b) {
    int n = cmp(a, b);
    uint64_t enc = (n < 0) ? getOrderLT()
                : (n > 0) ? getOrderGT()
                          : getOrderEQ();
    return Export::decode(enc);
}

int cmp3(void* a, void* b) {
    return cmp(a, b);
}

// ============================================================================
// Equality Operations
// ============================================================================

bool equal(void* a, void* b) {
    // Each pair put aside is compared from depth 0 again, which may put more aside.
    EqDeferred deferred;
    bool isEqual = eqHelp(a, b, 0, deferred);
    while (isEqual && !deferred.empty()) {
        auto [x, y] = deferred.back();
        deferred.pop_back();
        isEqual = eqHelp(x, y, 0, deferred);
    }
    return isEqual;
}

/// Returns whether the words `a` and `b`, two parts of Json.Values that are of no form a Json.Value has, are equal.
/// `Json.wrap` leaves such a word as it is, and `json::equal` calls this for two of them.
///
/// Each must be an embedded constant or a current heap word. Equal words are equal, and otherwise a constant is unequal
/// to anything. Two objects are compared by `equal`, so a constructor index or view bit in the words is not looked at.
static bool jsonOtherEq(uint64_t a, uint64_t b) {
    if (a == b) return true;
    if (isConstantBits(a) || isConstantBits(b)) return false;
    return equal(Allocator::resolveFast(hpFromBits(a)), Allocator::resolveFast(hpFromBits(b)));
}

/// Returns whether the list elements `aSlot` and `bSlot`, of kinds `aKind` and `bKind`, are equal. The answer, and the
/// meaning of `depth` and `deferred`, are those of `eqUnboxableSlot`.
static bool eqListElem(Elm::Allocator& allocator,
                       Elm::Unboxable aSlot, uint32_t aKind,
                       Elm::Unboxable bSlot, uint32_t bKind, int depth, EqDeferred& deferred) {
    if (aKind == bKind) {
        return eqUnboxableSlot(allocator, aSlot, bSlot, aKind, bKind, depth, deferred);
    }
    if (aKind == 0 || bKind == 0) {
        HPointer boxedHP = (aKind == 0) ? aSlot.p : bSlot.p;
        Elm::Unboxable prim = (aKind == 0) ? bSlot : aSlot;
        uint32_t primKind = (aKind == 0) ? bKind : aKind;
        void* boxedPtr = safeResolve(allocator, boxedHP);
        if (!boxedPtr) return false;
        Header* hdr = static_cast<Header*>(boxedPtr);
        if (hdr->tag == Tag_Int && primKind == 1) {
            return static_cast<ElmInt*>(boxedPtr)->value == prim.i;
        }
        if (hdr->tag == Tag_Float && primKind == 2) {
            return static_cast<ElmFloat*>(boxedPtr)->value == prim.f;
        }
        if (hdr->tag == Tag_Char && primKind == 3) {
            return static_cast<ElmChar*>(boxedPtr)->value == prim.c;
        }
        return false;
    }
    return false;
}

/// Returns whether the lists whose first nodes are at `a` and `b`, with any mixture of nodes, have the same length and
/// equal elements. Neither may be null. `depth` and `deferred` are as for `eqHelp`.
static bool eqListHybrid(void* a, void* b, int depth, EqDeferred& deferred) {
    auto& allocator = Allocator::instance();
    alloc::ListCursor ca(allocator.wrap(a));
    alloc::ListCursor cb(allocator.wrap(b));
    while (!ca.done() && !cb.done()) {
        if (!eqListElem(allocator, ca.current(), ca.currentKind(),
                        cb.current(), cb.currentKind(), depth, deferred)) {
            return false;
        }
        ca.next();
        cb.next();
    }
    return ca.done() && cb.done();
}

// This is kept small because it is called at every level. An object equals itself. Otherwise it compares two `Custom`
// objects with the same constructor field by field, unless the constructor is that of a Dict node, a SeqDict or a
// finished Json.Value, which compare by content. Such pairs, all others, and any pair beyond the depth limit go to
// `eqHelpGeneral`.
static bool eqHelp(void* a, void* b, int depth, EqDeferred& deferred) {
    if (a == b) return true;
    if (a && b && depth <= 100 && getHeader(a)->tag == Tag_Custom && getHeader(b)->tag == Tag_Custom) {
        Custom* ac = static_cast<Custom*>(a);
        Custom* bc = static_cast<Custom*>(b);
        const u16 ctor = ac->ctor;
        if (ctor == bc->ctor && !isDictCtor(ctor) && ctor != CTOR_SEQDICT &&
            !(json::isJsonCtor(ctor) && ctor <= json::kView)) {
            const u32 fieldCount = ac->header.size;
            if (fieldCount != bc->header.size) return false;
            auto& allocator = Allocator::instance();
            for (u32 i = 0; i < fieldCount; ++i) {
                uint32_t aKind = static_cast<uint32_t>(Elm::customSlotKind(ac, i));
                uint32_t bKind = static_cast<uint32_t>(Elm::customSlotKind(bc, i));
                if (!eqUnboxableSlot(allocator, ac->values[i], bc->values[i], aKind, bKind, depth, deferred)) return false;
            }
            return true;
        }
    }
    return eqHelpGeneral(a, b, depth, deferred);
}

namespace {
/// Returns whether the `n` elements of type `T` at `a` equal those at `b`, each pair compared by `==`. For a
/// floating-point `T`, NaN is therefore unequal to itself and -0 equals +0.
///
/// `T` must be the type the elements were stored as. The addresses need not be aligned for it.
template <typename T>
bool tensorElementsEqualAs(const u8* a, const u8* b, i64 n) {
    for (i64 i = 0; i < n; i++) {
        T x, y;
        std::memcpy(&x, a + i * sizeof(T), sizeof(T));
        std::memcpy(&y, b + i * sizeof(T), sizeof(T));
        if (!(x == y)) return false;
    }
    return true;
}

/// Returns whether the tensors `ta` and `tb` have equal elements: floating-point ones by `==`, and others by their
/// bytes. The two must have the same `dtype` and dimensions. Neither may be null.
bool tensorElementsEqual(const ElmTensor* ta, const ElmTensor* tb) {
    const i64 n = tensorCount(ta);
    const u8* a = tensorData(ta);
    const u8* b = tensorData(tb);
    switch (ta->dtype) {
        case TDT_F64: return tensorElementsEqualAs<double>(a, b, n);
        case TDT_F32: return tensorElementsEqualAs<float>(a, b, n);
        default:
            return n == 0 || std::memcmp(a, b, static_cast<size_t>(n) * tensorElemWidth(ta->dtype)) == 0;
    }
}
} // namespace

static bool eqHelpGeneral(void* a, void* b, int depth, EqDeferred& deferred) {
    if (a == b) return true;

    if (!a || !b) return alloc::isZeroLengthString(a ? a : b);

    Tag tagA = getTag(a);
    Tag tagB = getTag(b);

    // Checked before the tags are compared, because the forms of a String have different tags, as do those of Bytes.
    if (alloc::isString(a) && alloc::isString(b)) {
        return StringOps::equal(a, b);
    }

    if (alloc::isByteBuffer(a) && alloc::isByteBuffer(b)) {
        auto va = alloc::byteBufferView(a);
        auto vb = alloc::byteBufferView(b);
        if (va.length != vb.length) return false;
        if (va.length == 0) return true;
        return std::memcmp(va.data, vb.data, va.length) == 0;
    }

    // A cell and a chunk view have different tags but can begin equal lists.
    if (tagA != tagB) {
        if (isListNode(a) && isListNode(b)) {
            return eqListHybrid(a, b, depth, deferred);
        }
        return false;
    }

    // `equal` compares the pair later, from depth 0.
    if (depth > 100) {
        deferred.emplace_back(a, b);
        return true;
    }

    auto& allocator = Allocator::instance();

    switch (tagA) {
        case Tag_Int: {
            ElmInt* ai = static_cast<ElmInt*>(a);
            ElmInt* bi = static_cast<ElmInt*>(b);
            return ai->value == bi->value;
        }

        case Tag_Float: {
            ElmFloat* af = static_cast<ElmFloat*>(a);
            ElmFloat* bf = static_cast<ElmFloat*>(b);
            return af->value == bf->value;
        }

        case Tag_Char: {
            ElmChar* ac = static_cast<ElmChar*>(a);
            ElmChar* bc = static_cast<ElmChar*>(b);
            return ac->value == bc->value;
        }

        case Tag_String: {
            return StringOps::equal(a, b);
        }

        case Tag_Tuple2: {
            Elm::Tuple2* atup = static_cast<Elm::Tuple2*>(a);
            Elm::Tuple2* btup = static_cast<Elm::Tuple2*>(b);
            Header* ahdr = getHeader(a);
            Header* bhdr = getHeader(b);
            if (!eqUnboxableSlot(allocator, atup->a, btup->a,
                                  Elm::tupleFieldKind(ahdr->unboxed, 0),
                                  Elm::tupleFieldKind(bhdr->unboxed, 0), depth, deferred)) return false;
            return eqUnboxableSlot(allocator, atup->b, btup->b,
                                    Elm::tupleFieldKind(ahdr->unboxed, 1),
                                    Elm::tupleFieldKind(bhdr->unboxed, 1), depth, deferred);
        }

        case Tag_Hashed: {
            // Different stored hashes are taken to mean different values, which saves walking them.
            ElmHashed* ah = static_cast<ElmHashed*>(a);
            ElmHashed* bh = static_cast<ElmHashed*>(b);
            if (ah->hash != bh->hash) return false;
            return eqUnboxableSlot(allocator, ah->value, bh->value, hashedValueKind(ah), hashedValueKind(bh),
                                   depth, deferred);
        }

        case Tag_Tensor: {
            // Tensors with different element types are unequal even if the numbers in them agree.
            const ElmTensor* ta = static_cast<const ElmTensor*>(a);
            const ElmTensor* tb = static_cast<const ElmTensor*>(b);
            if (ta->dtype != tb->dtype || ta->rank != tb->rank) return false;
            if (std::memcmp(ta->dims, tb->dims, 8u * ta->rank) != 0) return false;
            return tensorElementsEqual(ta, tb);
        }

        case Tag_Tuple3: {
            Elm::Tuple3* atup = static_cast<Elm::Tuple3*>(a);
            Elm::Tuple3* btup = static_cast<Elm::Tuple3*>(b);
            Header* ahdr = getHeader(a);
            Header* bhdr = getHeader(b);
            if (!eqUnboxableSlot(allocator, atup->a, btup->a,
                                  Elm::tupleFieldKind(ahdr->unboxed, 0),
                                  Elm::tupleFieldKind(bhdr->unboxed, 0), depth, deferred)) return false;
            if (!eqUnboxableSlot(allocator, atup->b, btup->b,
                                  Elm::tupleFieldKind(ahdr->unboxed, 1),
                                  Elm::tupleFieldKind(bhdr->unboxed, 1), depth, deferred)) return false;
            return eqUnboxableSlot(allocator, atup->c, btup->c,
                                    Elm::tupleFieldKind(ahdr->unboxed, 2),
                                    Elm::tupleFieldKind(bhdr->unboxed, 2), depth, deferred);
        }

        case Tag_Cons: {
            // When either spine reaches a chunk view, the cursor walk takes over the rest of both.
            Cons* ax = static_cast<Cons*>(a);
            Cons* bx = static_cast<Cons*>(b);

            while (ax && bx) {
                Header* ahdr = getHeader(ax);
                Header* bhdr = getHeader(bx);
                if (ahdr->tag != Tag_Cons || bhdr->tag != Tag_Cons) {
                    return eqListHybrid(ax, bx, depth, deferred);
                }

                if (!eqListElem(allocator, ax->head,
                                Elm::tupleFieldKind(ahdr->unboxed, 0),
                                bx->head,
                                Elm::tupleFieldKind(bhdr->unboxed, 0),
                                depth, deferred)) {
                    return false;
                }

                ax = alloc::isNil(ax->tail)
                         ? nullptr
                         : static_cast<Cons*>(safeResolve(allocator, ax->tail));
                bx = alloc::isNil(bx->tail)
                         ? nullptr
                         : static_cast<Cons*>(safeResolve(allocator, bx->tail));
            }

            return ax == nullptr && bx == nullptr;
        }

        case Tag_ConsChunk:
            return eqListHybrid(a, b, depth, deferred);

        case Tag_Custom: {
            Custom* ac = static_cast<Custom*>(a);
            Custom* bc = static_cast<Custom*>(b);

            // Two Dicts with the same entries can have different trees.
            if (isDictCtor(ac->ctor) || isDictCtor(bc->ctor)) {
                return dictEq(a, b, depth, deferred);
            }

            // Two SeqDicts with the same entries in the same order can differ inside.
            if (ac->ctor == CTOR_SEQDICT && bc->ctor == CTOR_SEQDICT) {
                return seqDictEq(ac, bc, depth, deferred);
            }

            // Finished Json.Values compare as JSON, so two with different constructors can be equal: an Int and a
            // Float, or an array and a JSON view of a list. The tags above `kView` are those of builder cells, which
            // are parts of unfinished ones.
            if (json::isJsonCtor(ac->ctor) && json::isJsonCtor(bc->ctor) && ac->ctor <= json::kView &&
                bc->ctor <= json::kView) {
                return json::equal(hpBits(allocator.wrap(a)), hpBits(allocator.wrap(b)), &jsonOtherEq);
            }

            if (ac->ctor != bc->ctor) return false;

            u32 fieldCount = ac->header.size;
            if (fieldCount != bc->header.size) return false;

            for (u32 i = 0; i < fieldCount; ++i) {
                uint32_t aKind = static_cast<uint32_t>(Elm::customSlotKind(ac, i));
                uint32_t bKind = static_cast<uint32_t>(Elm::customSlotKind(bc, i));
                if (!eqUnboxableSlot(allocator, ac->values[i], bc->values[i], aKind, bKind, depth, deferred)) return false;
            }

            return true;
        }

        case Tag_Record: {
            Record* ar = static_cast<Record*>(a);
            Record* br = static_cast<Record*>(b);

            u32 fieldCount = ar->header.size;
            if (fieldCount != br->header.size) return false;

            for (u32 i = 0; i < fieldCount; ++i) {
                uint32_t aKind = static_cast<uint32_t>(Elm::recordSlotKind(ar, i));
                uint32_t bKind = static_cast<uint32_t>(Elm::recordSlotKind(br, i));
                if (!eqUnboxableSlot(allocator, ar->values[i], br->values[i], aKind, bKind, depth, deferred)) return false;
            }

            return true;
        }

        case Tag_Array: {
            ElmArray* aa = static_cast<ElmArray*>(a);
            ElmArray* ba = static_cast<ElmArray*>(b);

            if (aa->length != ba->length) return false;

            uint32_t aKind = aa->header.unboxed & 0x3;
            uint32_t bKind = ba->header.unboxed & 0x3;

            // An array has one kind for all its elements. Two arrays of one type should have the same kind, except that
            // the kind of an empty one does not matter, but nothing here relies on that.
            for (u32 i = 0; i < aa->length; ++i) {
                if (!eqUnboxableSlot(allocator, aa->elements[i], ba->elements[i], aKind, bKind, depth, deferred)) return false;
            }

            return true;
        }

        case Tag_ByteBuffer: {
            // Unreachable: the `isByteBuffer` test above already took every Bytes pair.
            auto va = alloc::byteBufferView(a);
            auto vb = alloc::byteBufferView(b);
            if (va.length != vb.length) return false;
            if (va.length == 0) return true;
            return std::memcmp(va.data, vb.data, va.length) == 0;
        }

        case Tag_Closure:
            return false;

        default:
            return false;
    }
}

static bool seqDictEq(Custom* a, Custom* b, int depth, EqDeferred& deferred) {
    static const bool validate = [] {
        const char* v = std::getenv("ECO_SEQDICT_VALIDATE");
        return v != nullptr && std::string(v) == "1";
    }();
    if (validate) {
        for (Custom* d : {a, b}) {
            std::string why;
            if (!validateSeqDict(d, &why)) {
                std::fprintf(stderr, "SeqDict validation failed: %s\n", why.c_str());
                std::abort();
            }
        }
    }
    // One entry's key and value slots with their kinds. A heap word in it is not rooted.
    struct Entry { Elm::Unboxable key, value; uint32_t keyKind, valueKind; };
    std::vector<Entry> as, bs;
    // Returns a callback that appends each entry it is given to `out`.
    auto collect = [](std::vector<Entry>& out) {
        return [&out](Elm::Unboxable k, uint32_t kk, Elm::Unboxable v, uint32_t vk) {
            out.push_back(Entry{k, v, kk, vk});
            return true;
        };
    };
    forEachSeqDictEntry(a, collect(as));
    forEachSeqDictEntry(b, collect(bs));
    if (as.size() != bs.size()) return false;
    auto& allocator = Allocator::instance();
    for (size_t i = 0; i < as.size(); ++i) {
        if (!eqUnboxableSlot(allocator, as[i].key, bs[i].key, as[i].keyKind, bs[i].keyKind, depth, deferred) ||
            !eqUnboxableSlot(allocator, as[i].value, bs[i].value, as[i].valueKind, bs[i].valueKind, depth,
                             deferred)) {
            return false;
        }
    }
    return true;
}

// Walks both trees in key order and in step, each with a stack of the nodes whose entries are still to come. A node is
// `RBNode_elm_builtin color key value left right`, in fields 0 to 4.
static bool dictEq(void* a, void* b, int depth, EqDeferred& deferred) {
    auto& allocator = Allocator::instance();

    // Returns the `Custom` a subtree's word refers to, or null if the word is a constant, as for the empty Dict, or
    // refers to another type of object.
    auto resolveCustom = [&allocator](HPointer hp) -> Custom* {
        if (alloc::isConstant(hp)) return nullptr;
        void* obj = Allocator::resolveFast(hp);
        Header* hdr = static_cast<Header*>(obj);
        if (hdr->tag != Tag_Custom) return nullptr;
        return static_cast<Custom*>(obj);
    };

    // Pushes `node`, its left child, that one's left child and so on, up to the first that is not a Dict node.
    auto pushLeftSpine = [&resolveCustom](std::vector<Custom*>& stack, Custom* node) {
        while (node != nullptr && node->ctor == CTOR_DICT_RBNODE) {
            stack.push_back(node);
            node = resolveCustom(node->values[3].p);
        }
    };

    std::vector<Custom*> aStack, bStack;
    pushLeftSpine(aStack, static_cast<Custom*>(a));
    pushLeftSpine(bStack, static_cast<Custom*>(b));

    while (!aStack.empty() && !bStack.empty()) {
        Custom* aNode = aStack.back(); aStack.pop_back();
        Custom* bNode = bStack.back(); bStack.pop_back();

        uint32_t aKKind = static_cast<uint32_t>(Elm::fieldKind(aNode->unboxed, 1));
        uint32_t bKKind = static_cast<uint32_t>(Elm::fieldKind(bNode->unboxed, 1));
        if (!eqUnboxableSlot(allocator, aNode->values[1], bNode->values[1],
                              aKKind, bKKind, depth, deferred)) {
            return false;
        }

        uint32_t aVKind = static_cast<uint32_t>(Elm::fieldKind(aNode->unboxed, 2));
        uint32_t bVKind = static_cast<uint32_t>(Elm::fieldKind(bNode->unboxed, 2));
        if (!eqUnboxableSlot(allocator, aNode->values[2], bNode->values[2],
                              aVKind, bVKind, depth, deferred)) {
            return false;
        }

        pushLeftSpine(aStack, resolveCustom(aNode->values[4].p));
        pushLeftSpine(bStack, resolveCustom(bNode->values[4].p));
    }

    return aStack.empty() && bStack.empty();
}

bool notEqual(void* a, void* b) {
    return !equal(a, b);
}

/// Returns whether `a` and `b` are both Float objects, and if so stores their values in `x` and `y`. Otherwise `x` and
/// `y` are not written. Either address may be null.
static bool bothFloats(void* a, void* b, double& x, double& y) {
    if (!a || !b || getTag(a) != Tag_Float || getTag(b) != Tag_Float) return false;
    x = static_cast<ElmFloat*>(a)->value;
    y = static_cast<ElmFloat*>(b)->value;
    return true;
}

bool lt(void* a, void* b) {
    double x, y;
    if (bothFloats(a, b, x, y)) return x < y;
    return cmp(a, b) < 0;
}

bool le(void* a, void* b) {
    double x, y;
    if (bothFloats(a, b, x, y)) return x <= y;
    return cmp(a, b) <= 0;
}

bool gt(void* a, void* b) {
    double x, y;
    if (bothFloats(a, b, x, y)) return x > y;
    return cmp(a, b) > 0;
}

bool ge(void* a, void* b) {
    double x, y;
    if (bothFloats(a, b, x, y)) return x >= y;
    return cmp(a, b) >= 0;
}

// ============================================================================
// Append Operation
// ============================================================================

HPointer append(void* a, void* b) {
    assert((a || b) && "Utils::append: both operands are constants; the export returns one of them");
    if (!a) return Allocator::instance().wrap(b);
    if (!b) return Allocator::instance().wrap(a);

    Tag tagA = getTag(a);
    Tag tagB = getTag(b);

    if (alloc::isString(a) && alloc::isString(b)) {
        return StringOps::append(a, b);
    }

    if (tagA == Tag_Cons || tagA == Tag_ConsChunk) {
        HPointer listA = Allocator::instance().wrap(a);
        HPointer listB = Allocator::instance().wrap(b);
        return ListOps::append(listA, listB);
    }

    // `++` takes only Strings and lists, so well-typed operands do not get here.
    return Allocator::instance().wrap(a);
}

} // namespace Elm::Kernel::Utils
