#pragma once

// Natively compiled loops over a list of Int, Float or Char load each element as raw bits, without testing whether it
// is raw or boxed. If the list held a pointer to a boxed number instead, the loop would compute with the pointer.
// This component stops the program with a message when it finds such a slot, or when other code reports one.
//
// A slot of a heap object has a kind: 0 for an `HPointer`, which refers to a heap object or is an embedded constant, 1
// for a raw Int, 2 for a raw Float and 3 for a raw Char. A boxed primitive is an `ElmInt`, `ElmFloat` or `ElmChar`, a
// heap object that holds one such value. A list node is either a cons cell, which holds one element, or a `ConsChunk`,
// which refers to a run of elements in a block called a list backing (`ListBacking`). Two rules, named G1 and G2 in the
// messages, keep boxed primitives away from code that expects raw ones:
//
//   - G1: a cons cell, list backing or array (`ElmArray`) whose elements are Int, Float or Char holds them raw, with
//     the kind of that type. The same holds for the value in an `ElmHashed`, the heap object of Elm's
//     `Hash.Hashed`, and for the payload of a `Dynamic`, a `Custom` with the constructor index `CTOR_DYNAMIC`. The
//     kind of a `ConsChunk` equals the kind of its backing.
//   - G2: a closure whose Elm result type is Int, Float or Char returns the result raw.
//
// The G1 checks in this component do not know the Elm type of an element. They take it that a boxed Int can only be a
// value of type Int, and likewise for Float and Char, so they treat a boxed primitive in a kind-0 slot of one of these
// objects as a defect whatever the type.
//
// Two functions here look for some G1 defects in builds with `ECO_HEAP_VALIDATE`. `validateListSlotKind` checks an
// element that a runtime function is about to store in a list. `validateCanonicalKinds` checks an object already in the
// heap, and the nursery collectors call it on objects that have survived, which also reaches cells that compiled code
// allocated inline without a store check. In other builds both do nothing. `canonicalKindDefect` is for code that comes
// upon a defect by itself, under either rule, and aborts in every build.

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "Heap.hpp"

#include <cstdio>
#include <cstdlib>

namespace Elm {

/// A position in the source code, used to name the place that stored a bad element.
///
/// As a default argument, `SiteLoc::current()` gives the position of the call that omitted the argument. `file` and
/// `function` point at string constants of the program.
struct SiteLoc {
    const char* file;
    unsigned line;
    const char* function;
    /// Returns the position of the call to `current`, or, where that call is itself a default argument, of the call
    /// that uses the default. Call it without arguments: the defaults are compiler builtins that supply the position.
    static constexpr SiteLoc current(const char* f = __builtin_FILE(), unsigned l = __builtin_LINE(),
                                     const char* fn = __builtin_FUNCTION()) {
        return SiteLoc{f, l, fn};
    }
};

/// Returns the number of `G1SyntheticHeapScope`s open on the calling thread. `validateListSlotKind` and
/// `validateCanonicalKinds` check nothing while it is not 0.
///
/// Each thread has its own count, so a scope covers only the checks made on the thread that opened it. The reference is
/// valid until that thread ends.
inline int& g1SyntheticDepth() {
    static thread_local int depth = 0;
    return depth;
}

/// A scope in which `validateListSlotKind` and `validateCanonicalKinds` check nothing on the thread that opened it.
///
/// It is for code that deliberately puts boxed primitives in the kind-0 slots of the objects those functions check.
/// The scope lasts from its construction to its destruction. `canonicalKindDefect` still aborts inside it. Scopes may
/// nest. A scope must be destroyed on the thread that created it.
struct G1SyntheticHeapScope {
    /// Opens the scope on the calling thread.
    G1SyntheticHeapScope() { ++g1SyntheticDepth(); }
    ~G1SyntheticHeapScope() { --g1SyntheticDepth(); }
    G1SyntheticHeapScope(const G1SyntheticHeapScope&) = delete;
    G1SyntheticHeapScope& operator=(const G1SyntheticHeapScope&) = delete;
};

/// Writes a message that a value broke G1 or G2 to stderr, and aborts, in every build.
///
/// It is for code that needs a raw Int, Float or Char and finds a boxed one, or finds a primitive of another kind.
/// `what` says what was found and `where` says which function or module found it. Neither may be null.
[[noreturn]] inline void canonicalKindDefect(const char* what, const char* where) {
    std::fprintf(stderr, "eco: canonical-kind defect (G1/G2, HEAP_046, REP_CLOSURE_003): %s in %s\n", what, where);
    std::fflush(stderr);
    std::abort();
}

#if ECO_HEAP_VALIDATE
/// The declaration of a last parameter `loc`, a `SiteLoc` that defaults to the caller's position, with the comma before
/// it.
///
/// A function that stores list elements can put it directly after its other parameters, so that a failed check names
/// the function's caller. It is empty without `ECO_HEAP_VALIDATE`, so that the extra argument does not make small store
/// functions harder to inline.
#define ECO_G1_SITE_PARAM , ::Elm::SiteLoc loc = ::Elm::SiteLoc::current()
/// The argument that passes the `loc` of `ECO_G1_SITE_PARAM` on to another function, with the comma before it. Empty
/// without `ECO_HEAP_VALIDATE`.
#define ECO_G1_SITE , loc
#else
#define ECO_G1_SITE_PARAM
#define ECO_G1_SITE
#endif

#if ECO_HEAP_VALIDATE

/// The default `judge` of `g1SlotTag` and `validateCanonicalKinds`: a predicate that lets every child, an object that a
/// slot refers to, be read.
struct G1AnyChild {
    /// Returns true for any address.
    bool operator()(const void*) const { return true; }
};

/// Returns the tag of the object that `v`, a slot of kind 0, refers to, or `Tag_Free` if there is nothing to check: `v`
/// is an embedded constant or a null word, `judge` returns false for the object's address, or the object has been
/// forwarded.
///
/// The object's header is read only after `judge` has returned true for its address.
template <typename Judge = G1AnyChild>
inline u32 g1SlotTag(Unboxable v, const Judge& judge = Judge{}) {
    HPointer hp = v.p;
    if (hp.ptr_ind != 0 || hp.ptr == 0) return Tag_Free;
    void* obj = hpToAddr(hp);
    if (obj == nullptr || !judge(obj)) return Tag_Free;
    u32 tag = getHeader(obj)->tag;
    return tag == Tag_Forward ? static_cast<u32>(Tag_Free) : tag;
}

/// Returns whether `tag` is that of a boxed Int, Float or Char.
inline bool g1IsBoxedPrimitiveTag(u32 tag) {
    return tag == Tag_Int || tag == Tag_Float || tag == Tag_Char;
}

/// Writes a message that `obj` has a boxed primitive in a slot of kind 0 to stderr, and aborts.
///
/// `what` describes `obj`, `index` is the slot, `childTag` is the boxed primitive's tag, and `where` names the check's
/// caller. `obj` is printed as an address and not read. `what` and `where` must not be null.
[[noreturn]] inline void g1Fail(const char* what, const void* obj, u32 index, u32 childTag,
                                const char* where) {
    std::fprintf(stderr,
                 "[heap-validate] G1 (HEAP_046): %s %p holds a boxed primitive (tag %u) in a kind-0 slot "
                 "at %u, found at %s\n",
                 what, obj, childTag, index, where);
    std::fflush(stderr);
    std::abort();
}

/// Aborts with a message naming `loc` if `v`, about to be stored in a list with slot kind `kind`, is a boxed Int, Float
/// or Char and the kind is 0. Only the low two bits of `kind` count.
///
/// A raw element is not checked, because its bits do not show whether its kind is right. Nothing is checked inside a
/// `G1SyntheticHeapScope`.
inline void validateListSlotKind(Unboxable v, u8 kind,
                                 SiteLoc loc = SiteLoc::current()) {
    if ((kind & 0x3) != 0 || g1SyntheticDepth() != 0) return;
    u32 tag = g1SlotTag(v);
    if (!g1IsBoxedPrimitiveTag(tag)) return;
    std::fprintf(stderr,
                 "[heap-validate] G1 (HEAP_046): a boxed primitive (tag %u) stored as a kind-0 list "
                 "element at %s:%u (%s)\n",
                 tag, loc.file, loc.line, loc.function);
    std::fflush(stderr);
    std::abort();
}

/// Aborts with a message naming `where` if the heap object `obj` has one of the G1 defects described next.
///
/// In a cons cell, list backing, array, `ElmHashed` or `Dynamic`, no slot of kind 0 may refer to a boxed Int, Float or
/// Char. Only the slots in use are read, and of a `Dynamic` only the payload. A slot of any other kind is not checked,
/// so a raw element of the wrong kind passes. A `ConsChunk` must have the kind of its backing; the elements are checked
/// when the backing itself is passed. Any other object passes. Nothing is checked inside a `G1SyntheticHeapScope`.
///
/// `obj` and `where` must not be null, and the slots read must already hold current addresses, so a collector calls
/// this after it has updated them. `judge` is called with the address of a child, a `const void*`, and returns
/// whether the child may be read. A child it declines is not checked. A caller passes one when some children must not
/// be read.
template <typename Judge = G1AnyChild>
inline void validateCanonicalKinds(const void* obj, const char* where, const Judge& judge = Judge{}) {
    if (g1SyntheticDepth() != 0) return;
    const Header* hdr = getHeader(const_cast<void*>(obj));
    switch (hdr->tag) {
        case Tag_Cons: {
            if ((hdr->unboxed & 0x3) != 0) return;
            const Cons* c = static_cast<const Cons*>(obj);
            u32 t = g1SlotTag(c->head, judge);
            if (g1IsBoxedPrimitiveTag(t)) g1Fail("cons cell", obj, 0, t, where);
            return;
        }
        case Tag_ListBacking: {
            if ((hdr->unboxed & 0x3) != 0) return;
            const ListBacking* lb = static_cast<const ListBacking*>(obj);
            for (u32 i = lb->hd; i < hdr->size; i++) {
                u32 t = g1SlotTag(lb->elems[i], judge);
                if (g1IsBoxedPrimitiveTag(t)) g1Fail("list backing", obj, i, t, where);
            }
            return;
        }
        case Tag_ConsChunk: {
            const ConsChunk* cv = static_cast<const ConsChunk*>(obj);
            if (cv->backing.ptr_ind != 0 || cv->backing.ptr == 0) return;
            void* b = hpToAddr(cv->backing);
            if (b == nullptr || !judge(b) || getHeader(b)->tag != Tag_ListBacking) return;
            if ((getHeader(b)->unboxed & 0x3) != (hdr->unboxed & 0x3)) {
                std::fprintf(stderr,
                             "[heap-validate] G1 (HEAP_046): chunk view %p has kind %u but its backing %p "
                             "has kind %u, found at %s\n",
                             obj, static_cast<unsigned>(hdr->unboxed & 0x3), b,
                             static_cast<unsigned>(getHeader(b)->unboxed & 0x3), where);
                std::fflush(stderr);
                std::abort();
            }
            return;
        }
        case Tag_Array: {
            if ((hdr->unboxed & 0x3) != 0) return;
            const ElmArray* a = static_cast<const ElmArray*>(obj);
            for (u32 i = 0; i < a->length; i++) {
                u32 t = g1SlotTag(a->elements[i], judge);
                if (g1IsBoxedPrimitiveTag(t)) g1Fail("array", obj, i, t, where);
            }
            return;
        }
        case Tag_Hashed: {
            if ((hdr->unboxed & 0x3) != 0) return;
            const ElmHashed* hd = static_cast<const ElmHashed*>(obj);
            u32 t = g1SlotTag(hd->value, judge);
            if (g1IsBoxedPrimitiveTag(t)) g1Fail("Hashed wrapper", obj, 0, t, where);
            return;
        }
        case Tag_Custom: {
            const Custom* c = static_cast<const Custom*>(obj);
            if (c->ctor != CTOR_DYNAMIC || hdr->size != 2 || customSlotKind(c, 1) != 0) return;
            u32 t = g1SlotTag(c->values[1], judge);
            if (g1IsBoxedPrimitiveTag(t)) g1Fail("Dynamic payload", obj, 1, t, where);
            return;
        }
        default:
            return;
    }
}

#else

/// Does nothing. The version for builds with `ECO_HEAP_VALIDATE` checks the element.
inline void validateListSlotKind(Unboxable, u8) {}
/// Does nothing, and never calls the predicate. The version for builds with `ECO_HEAP_VALIDATE` checks the object.
template <typename Judge = int>
inline void validateCanonicalKinds(const void*, const char*, const Judge& = Judge{}) {}

#endif

}  // namespace Elm
