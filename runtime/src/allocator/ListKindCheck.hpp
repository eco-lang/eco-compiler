#pragma once

// G1 check (plans/eco-span-02, HEAP_046): a list cell, list backing or JsArray that holds an Int, Float
// or Char holds it raw, with that primitive's slot kind. A kind-00 slot of these objects never holds a
// boxed `ElmInt`, `ElmFloat` or `ElmChar`. The rule needs no static type: under MONO_028 a boxed Int
// only ever has the static type Int, so such a slot is a violation whatever the element type. A chunk
// view's kind also equals its backing's. The same holds for a `Hash.Hashed` wrapper's value (HEAP_089) and
// a Dynamic's payload (HEAP_092), which hold a primitive raw (plans/primitive-boxing-elimination.md).
//
// Compiled list loops rely on this: the list-cursor expansion (`expandListCursorMarker`) loads a head
// raw with no kind test.
//
// Everything here is compiled only under ECO_HEAP_VALIDATE. The store checks call
// `validateListSlotKind` where a kernel stores a list element; the collectors call
// `validateCanonicalKinds` on every object they copy, promote or mark, which also covers compiled
// code's inline cons allocation.

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "Heap.hpp"

#include <cstdio>
#include <cstdlib>

namespace Elm {

// The source position of a store site, as `std::source_location` gives it, built from the compiler
// builtins (`<source_location>` is unavailable with this toolchain). Used as a default argument,
// `SiteLoc::current()` names the caller's call site. Only validate builds take it: in a release build
// the extra by-value argument kept `ListChainWriter::put` and `alloc::cons` out of line (a call per list
// element, measured on the benchmark suite), so the store helpers declare the parameter with
// `ECO_G1_SITE_PARAM` and pass it on with `ECO_G1_SITE`, which are empty there.
struct SiteLoc {
    const char* file;
    unsigned line;
    const char* function;
    static constexpr SiteLoc current(const char* f = __builtin_FILE(), unsigned l = __builtin_LINE(),
                                     const char* fn = __builtin_FUNCTION()) {
        return SiteLoc{f, l, fn};
    }
};

// The depth of open `G1SyntheticHeapScope`s on this thread; the checks below do nothing while it is
// not 0. Thread-local and not shared: every check runs on the mutator thread that opened the scope (the
// store checks, and the collector walks, which run on the thread that collects, after any workers join).
inline int& g1SyntheticDepth() {
    static thread_local int depth = 0;
    return depth;
}

// Marks the heap built while it is open as synthetic: a GC unit test that builds lists and arrays of
// arbitrary heap objects (boxed Ints among them) to exercise a collector, not an Elm heap. The G1 checks
// are skipped for its lifetime. Only tests open one.
struct G1SyntheticHeapScope {
    G1SyntheticHeapScope() { ++g1SyntheticDepth(); }
    ~G1SyntheticHeapScope() { --g1SyntheticDepth(); }
    G1SyntheticHeapScope(const G1SyntheticHeapScope&) = delete;
    G1SyntheticHeapScope& operator=(const G1SyntheticHeapScope&) = delete;
};

// Reports a value that G1 or G2 rules out reaching a place that used to convert it, and aborts, in every
// build: a boxed Int, Float or Char where a list or array slot of its primitive kind was read, or a
// closure whose Elm result type is a primitive returning it boxed (plans/eco-span-02-canonical-kinds.md,
// P5: the conversions are gone, and no path falls back silently).
[[noreturn]] inline void canonicalKindDefect(const char* what, const char* where) {
    std::fprintf(stderr, "eco: canonical-kind defect (G1/G2, HEAP_046, REP_CLOSURE_003): %s in %s\n", what, where);
    std::fflush(stderr);
    std::abort();
}

#if ECO_HEAP_VALIDATE
#define ECO_G1_SITE_PARAM , ::Elm::SiteLoc loc = ::Elm::SiteLoc::current()
#define ECO_G1_SITE , loc
#else
#define ECO_G1_SITE_PARAM
#define ECO_G1_SITE
#endif

#if ECO_HEAP_VALIDATE

struct G1AnyChild {
    bool operator()(const void*) const { return true; }
};

// Returns the tag of the object the boxed slot `v` points at, or `Tag_Free` for an embedded constant,
// a null word, a forwarded object or a child `judge` declines, none of which this check judges.
template <typename Judge = G1AnyChild>
inline u32 g1SlotTag(Unboxable v, const Judge& judge = Judge{}) {
    HPointer hp = v.p;
    if (hp.ptr_ind != 0 || hp.ptr == 0) return Tag_Free;
    void* obj = hpToAddr(hp);
    if (obj == nullptr || !judge(obj)) return Tag_Free;
    u32 tag = getHeader(obj)->tag;
    return tag == Tag_Forward ? static_cast<u32>(Tag_Free) : tag;
}

inline bool g1IsBoxedPrimitiveTag(u32 tag) {
    return tag == Tag_Int || tag == Tag_Float || tag == Tag_Char;
}

[[noreturn]] inline void g1Fail(const char* what, const void* obj, u32 index, u32 childTag,
                                const char* where) {
    std::fprintf(stderr,
                 "[heap-validate] G1 (HEAP_046): %s %p holds a boxed primitive (tag %u) in a kind-0 slot "
                 "at %u, found at %s\n",
                 what, obj, childTag, index, where);
    std::fflush(stderr);
    std::abort();
}

// Checks one list element about to be stored with slot kind `kind`. `loc` names the store site.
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

// Checks the heap object `obj` (any tag; only lists and arrays are judged) after a collector copied,
// promoted or marked it. Its slots must already hold current addresses. `where` names the caller. Only
// children for which `judge(child)` holds are read (a concurrent marker passes an old-generation test,
// so it never reads a nursery header).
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
            // A Hashed Int, Float or Char holds its value raw (HEAP_089, plans/primitive-boxing-elimination.md
            // step 6f): a boxed one in a kind-0 wrapper is a defect.
            if ((hdr->unboxed & 0x3) != 0) return;
            const ElmHashed* hd = static_cast<const ElmHashed*>(obj);
            u32 t = g1SlotTag(hd->value, judge);
            if (g1IsBoxedPrimitiveTag(t)) g1Fail("Hashed wrapper", obj, 0, t, where);
            return;
        }
        case Tag_Custom: {
            // A Dynamic holds an Int, Float or Char payload raw (HEAP_092, step 6e): a boxed one in its kind-0
            // payload slot is a defect.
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

inline void validateListSlotKind(Unboxable, u8) {}
template <typename Judge = int>
inline void validateCanonicalKinds(const void*, const char*, const Judge& = Judge{}) {}

#endif

}  // namespace Elm
