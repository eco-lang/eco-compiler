// C++ code in the runtime and the kernels makes Elm values and keeps references to them in ordinary variables, which
// the garbage collector cannot see. This component gives that code functions to build and read each kind of Elm
// value, and guards that show its variables to the collector, so that it is not left with a reference to an object
// that has moved or been freed.
//
// A minor collection may move any object in the nursery, where most objects start, and a collection may free any heap
// object that no *root* leads to. A root is a place that the collector knows of. The collector corrects the
// references in roots and in the objects it keeps, and no others. The rules here follow from that, and they use three
// terms:
//
// - A *GC point* is a call that may run a collection. A function below is one when its comment says so. The others
//   never collect. Inside a `NoCollectScope` that no `AllowCollectScope` has lifted, a GC point that has to collect
//   aborts the process.
// - An `HPointer` is *current* if no GC point has run since it was returned by a call, or read from a root or from an
//   object whose address was itself good. An embedded constant is always current. Every `HPointer` given to a
//   function here must be current.
// - After a GC point, an `HPointer` in a variable that is not a root is *stale*: it must not be used, even to be
//   stored. A raw address, such as `Allocator::resolveFast` returns, is stale too, even if the `HPointer` it came
//   from is rooted. It must be taken again from the root.
//
// Embedded constants never go stale. A body of a large String or Bytes, an object in `PermanentSpace` or
// `SnapshotSpace`, and a heap object outside the nursery are not moved by a collection, so an address in one stays
// good for as long as the object lives. But code can seldom tell from a word which it has, and a collection may free
// a body or a heap object once no root leads to it. So code should root every word it needs after a GC point.
//
// There are three ways to work under these rules:
//
// - To keep a word across a GC point, root the variable that holds it with a `StackRootGuard`, a buffer of them with
//   a `StackRootRangeGuard`, or a sequence that grows with a `RootedSlots`. A helper that stores words in a new
//   object keeps them rooted while it allocates, unless its comment says otherwise. That does not correct the
//   caller's own variables: those that the caller has not rooted are stale afterwards. Nor is the result of a helper
//   rooted. If two arguments of one call are themselves calls that allocate, the result of the first is stale by the
//   time the second has run.
// - To build a list from many values, collect them in a `RootedSlots` or `RootedElems` and call `listFromPointers` or
//   `listFromUnboxables`. A loop of `cons` calls over a plain `std::vector` of words is wrong, because each call may
//   leave the words not yet used stale.
// - To use the contents of an object after a GC point, copy them out before it, or resolve the object again from a
//   root after it.
//
// Most helpers allocate with `eco_alloc_with_roots`, which corrects the `HPointer`s in the buffer it is given. That
// is why they copy their arguments into an array called `roots` and read them back after the call. No helper reports
// that the Elm heap is full: the process aborts.
//
// An Elm value does not change, and the collector depends on it: nothing records a reference from an old object to a
// young one, so a young reference written into an old object would be missed. (The hash slot that some objects carry
// holds no reference, and may be filled later.) A function that writes into an existing object, such as `arrayPush`,
// `closureCapture` or `ListChainWriter::put`, may therefore be used only on one that has not yet survived a
// collection, or on a *builder*. A builder is a young object with the `builder` bit set in its header. A collection
// may move it, but does not age or promote it, so it may be written until the bit is cleared, which must happen
// before Elm code can reach the object.
//
// A field of a heap object that can hold either an `HPointer` or a raw number has a *slot kind* of 2 bits: 0 for a
// boxed value, which is an `HPointer`, 1 for a raw Int, 2 for a raw Float and 3 for a raw Char. A Bool is always
// boxed. The kind decides whether the collector follows such a field, so a wrong kind either hides a reference from
// it or has it follow a number. The functions here do not check that a value matches the kind it is given, except
// where a comment says so. Some functions take a `bool is_boxed` instead of a kind. There `false` means Int, never
// Float or Char.
//
// A program must never make a heap object just to hold one Int, Float or Char, which this file calls a boxed Int,
// Float or Char. `BoxPolicy.hpp` holds the check for that. A list or array of such values must hold them raw
// (`ListKindCheck.hpp`).
//
// Everything that touches the heap or a root uses the calling thread's heap and shadow stacks (`RootSet`), so the
// thread must have a heap (`Allocator::initThread`).

#ifndef ECO_HEAP_HELPERS_H
#define ECO_HEAP_HELPERS_H

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "Heap.hpp"
#include "BoxPolicy.hpp"
#include "ListKindCheck.hpp"
#include "P1Census.hpp"
#include "RootSet.hpp"
#include "RootedSlots.hpp"
#include "RuntimeExports.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <initializer_list>

/// Whether the list builders of the runtime, here and elsewhere, may produce chunk chains, which the section "Chunk
/// chains" below describes.
///
/// It is false until `eco_enable_list_chunks` sets it, and is never cleared. `@main` begins with that call only in a
/// program compiled with chunked lists, so chunks are built only for code that can read them.
extern "C" bool eco_g_list_chunks;

/// Whether `cons` and `eco_alloc_cons` count each call with `eco_cons_site_tally`. It is set at program start if the
/// environment variable `ECO_CONS_SITES` is set, and is for measurement only.
extern "C" bool eco_g_cons_sites;
/// Counts one list cell against the return address `ra`, in a table of the calling thread. If `ECO_CONS_SITES` is
/// set, an exit handler prints a total and the most frequent addresses to stderr. They cover the thread that runs the
/// handler and the threads that have ended. Defined in RuntimeExports.cpp.
extern "C" void eco_cons_site_tally(void *ra);

namespace Elm {

// Declared here because StringOps.hpp includes this header.
namespace StringOps {
/// Builds a String from the `len` bytes at `data` if they are all ASCII. Stores it in `*out` and returns true.
///
/// Returns false, and leaves `*out` alone, if any byte is not ASCII, if `len` is 0 or above 0xFFFFFFFF, or if UTF-8
/// Strings are turned off in the allocator's configuration. The String is a UTF-8 leaf (`Tag_StringUtf8Leaf`), or,
/// where a leaf would reach the large-object threshold, a UTF-8 view of new Bytes. A GC point when it builds a
/// String. `data` is read after an allocation, so it must not point into the collected heap. `*out` is not rooted.
/// `out` must not be null, and nor must `data` unless `len` is 0. Defined in StringOps.cpp.
bool tryMakeAsciiString(const char* data, size_t len, HPointer* out);
}

/// Returns the descriptor for a closure that C++ code makes over the evaluator `fn`, which takes `stage_arity`
/// arguments and returns a value of the slot kind in the low 2 bits of `result_kind`.
///
/// Compiled code has a descriptor for each of its evaluators as static data. C++ code has only the function, so it
/// gets one here. Calls with the same `fn`, arity and kind return the same descriptor, which is never freed. It has
/// no direct entries (`EvaluatorDesc::sat`), so a call that supplies the last arguments goes to `fn` with an array of
/// all of them. Its `kinds` is 0, which does not mean that the parameters are boxed: a caller reads their kinds from
/// the closure, where `setClosureParamKind` can make some of them raw.
///
/// Any thread may call this, since a mutex guards the table. Aborts if there is no memory. Defined in
/// RuntimeExports.cpp.
const EvaluatorDesc* ecoDescForKernelEvaluator(EvalFunction fn,
                                               unsigned stage_arity,
                                               unsigned char result_kind);

// ============================================================================
// GC Stack Root Guard (RAII)
// ============================================================================

/// A scope in which up to four, or a list of, `HPointer` variables are roots: a collection that moves what one of
/// them refers to rewrites the variable.
///
/// Use one when code has an `HPointer` in a variable, calls a GC point, and uses the variable afterwards:
///
///     HPointer text = ...;
///     StackRootGuard guard(&text);
///     HPointer other = alloc::allocString(...);   // May collect, and so rewrite `text`.
///     return alloc::tuple2(alloc::boxed(text), alloc::boxed(other), 0);
///
/// The guard keeps the address of each variable, not its value, so the variable may be assigned while it is rooted,
/// and must outlive the guard. Whenever a collection may run it must hold an `HPointer`: a current reference, an
/// embedded constant or the null word, but not a raw Int or Float.
///
/// The destructor puts both of the thread's shadow stacks back as they were at construction. Guards, `RootedSlots`
/// and other users of those stacks must therefore end in the reverse of the order in which they began, on the same
/// thread. A guard can be neither copied nor moved.
class StackRootGuard {
public:
    /// Roots `*a`. `a` must not be null.
    StackRootGuard(HPointer* a) : saved_(ecoRootMark()) {
        ecoRoot1Push(a);
    }
    /// Roots `*a` and `*b`. Neither may be null.
    StackRootGuard(HPointer* a, HPointer* b) : saved_(ecoRootMark()) {
        ecoRoot1Push(a);
        ecoRoot1Push(b);
    }
    /// Roots `*a`, `*b` and `*c`. None may be null.
    StackRootGuard(HPointer* a, HPointer* b, HPointer* c) : saved_(ecoRootMark()) {
        ecoRoot1Push(a);
        ecoRoot1Push(b);
        ecoRoot1Push(c);
    }
    /// Roots `*a`, `*b`, `*c` and `*d`. None may be null.
    StackRootGuard(HPointer* a, HPointer* b, HPointer* c, HPointer* d)
        : saved_(ecoRootMark()) {
        ecoRoot1Push(a);
        ecoRoot1Push(b);
        ecoRoot1Push(c);
        ecoRoot1Push(d);
    }
    /// Roots each variable that `roots` names. A null entry is skipped.
    StackRootGuard(std::initializer_list<HPointer*> roots) : saved_(ecoRootMark()) {
        for (HPointer* r : roots) {
            // root-bounded: one push per pointer named at the call site; popped by the destructor
            if (r != nullptr) ecoRoot1Push(r);
        }
    }
    ~StackRootGuard() {
        ecoRootRelease(saved_);
    }

    StackRootGuard(const StackRootGuard&) = delete;
    StackRootGuard& operator=(const StackRootGuard&) = delete;

private:
    EcoRootMark saved_;   ///< Both shadow stacks' restore points from before construction.
};

/// A scope in which the slots of a contiguous buffer, such as the data of a `std::vector<HPointer>`, are roots.
///
/// The guard keeps the buffer's address and length, so the buffer must not be moved, shrunk or freed before the guard
/// ends. Its slots may be assigned meanwhile, and each rooted one must hold an `HPointer`, as for `StackRootGuard`.
/// Slots added after construction are not roots; `RootedSlots` is for a sequence that grows.
///
/// The destructor puts the thread's range stack back as it was at construction, so the nesting rule of
/// `StackRootGuard` applies. A guard can be neither copied nor moved.
class StackRootRangeGuard {
public:
    /// Roots slot `i` of the `count` slots at `base` if bit `i` of `hpointer_mask` is set. A slot past 63 is a root
    /// only if the mask is all ones, which roots every slot whatever `count` is. Does nothing if `base` is null or
    /// `count` is 0.
    StackRootRangeGuard(HPointer* base, size_t count, uint64_t hpointer_mask) {
        auto& rs = Allocator::instance().getRootSet();
        saved_ = rs.stackRangePoint();
        rs.pushStackRootRange(base, count, hpointer_mask);
    }
    ~StackRootRangeGuard() {
        Allocator::instance().getRootSet().restoreStackRangePoint(saved_);
    }
    StackRootRangeGuard(const StackRootRangeGuard&) = delete;
    StackRootRangeGuard& operator=(const StackRootRangeGuard&) = delete;
private:
    size_t saved_;   ///< The range stack's restore point from before construction.
};

namespace alloc {

// ============================================================================
// Embedded Constants
// ============================================================================

/// Returns the Empty constant. It is the one value of Unit, the empty record, the empty list, the empty String, the
/// empty Bytes and, for most Maybe types, `Nothing`. The functions after it with those names return the same word.
inline HPointer empty() {
    HPointer p{};
    p.ptr_ind = 1;
    p.constant = Const_Empty;
    return p;
}

/// Returns `[]`, the Empty constant.
inline HPointer listNil()     { return empty(); }
/// Returns `()`, the Empty constant.
inline HPointer unit()        { return empty(); }
/// Returns `Nothing` as kernels exchange it, the Empty constant. In a Maybe type that the compiler has made nullable,
/// `Nothing` may be another word (`spareWordFor`), which this does not return.
inline HPointer nothing()     { return empty(); }
/// Returns `""`, the Empty constant. A String object of length 0 must not be made.
inline HPointer emptyString() { return empty(); }
/// Returns `{}`, the Empty constant.
inline HPointer emptyRecord() { return empty(); }
/// Returns the empty Bytes, the Empty constant. A Bytes object of length 0 must not be made. The readers of Bytes
/// below take a null address for this value, which is what `resolveBytesOrNull` turns it into.
inline HPointer emptyBytes()  { return empty(); }

/// Returns True, an embedded constant.
inline HPointer elmTrue() {
    HPointer p{};
    p.ptr_ind = 1;
    p.constant = Const_True;
    return p;
}

/// Returns False, an embedded constant.
inline HPointer elmFalse() {
    HPointer p{};
    p.ptr_ind = 1;
    p.constant = Const_False;
    return p;
}

/// Returns whether `ptr` is an embedded constant, null-cons and spare words included, rather than a reference to a
/// heap object. The null word is not a constant.
inline bool isConstant(HPointer ptr) {
    return ptr.ptr_ind != 0;
}

/// Returns whether the list `ptr` is `[]`. The test is that of `isEmpty`.
inline bool isNil(HPointer ptr) {
    return Elm::isEmptyBits(Elm::hpBits(ptr));
}

/// Returns whether the String `ptr` is `""`. The test is that of `isEmpty`, so a String object of length 0 is not
/// found; `isZeroLengthString` finds one.
inline bool isEmptyString(HPointer ptr) {
    return Elm::isEmptyBits(Elm::hpBits(ptr));
}

/// Returns the same as `isConstant`.
inline bool isEmbeddedConstant(HPointer ptr) {
    return ptr.ptr_ind != 0;
}

/// Returns the address of the object `ptr` refers to, or null if `ptr` is an embedded constant, such as `[]`, `""` or
/// `True`, which has no object.
///
/// Use it for a value that may be a constant. `Allocator::resolve` must not be given one, and never returns null, so
/// a null test after it is no substitute. `ptr` must not be the null word; only `ECO_HEAP_VALIDATE` builds check
/// that. The address is stale after a GC point.
inline void* resolveOrNull(HPointer ptr) {
    if (ptr.ptr_ind != 0) return nullptr;
    return Allocator::resolveFast(ptr);
}

// ============================================================================
// Semantic HPointer constant predicates
// ============================================================================
//
// The tests on words that these build on, such as `isEmptyBits`, are in Heap.hpp.

/// Returns whether `p` is the Empty constant, whatever constructor index it carries.
///
/// A spare word, and Empty tagged as the field of a bare constructor (`WORD_TAG_MASK`), are therefore accepted too.
/// `isExactEmptyBits` accepts only the plain constant. A null-cons word is not accepted.
inline bool isEmpty(HPointer p) {
    return Elm::isEmptyBits(Elm::hpBits(p));
}

/// Returns whether `p` is `Nothing` as kernels exchange it. The test is that of `isEmpty`, so it is no use on a Maybe
/// type that the compiler has made nullable: there `Just ""` can be the word `""`, which this accepts.
inline bool isNothing(HPointer p)   { return isEmpty(p); }
/// Returns whether `p` is `()`. The test is that of `isEmpty`.
inline bool isUnit(HPointer p)      { return isEmpty(p); }
/// Returns whether `p` is `{}`. The test is that of `isEmpty`.
inline bool isEmptyRec(HPointer p)  { return isEmpty(p); }

/// Returns whether `p` is True or False, whatever constructor index it carries.
inline bool isBoolConst(HPointer p) {
    return p.ptr_ind != 0 && (p.constant & 2u) == 0;
}
/// Returns the value of the Bool `p`. The result means nothing if `p` is not True or False; nothing checks it.
inline bool boolValue(HPointer p) { return (p.constant & 1u) != 0; }

/// Aborts, in `ECO_HEAP_VALIDATE` builds, if `hp` points into a free part of the calling thread's nursery. Such a
/// word is usually one that was held unrooted across a GC point.
///
/// It is for a word about to be written into a heap field. A stale word that points anywhere else is not found. Does
/// nothing in other builds.
inline void validateNurseryHPtr(HPointer hp) {
#if ECO_HEAP_VALIDATE
    Allocator::instance().validateInNurserySafe(hp);
#else
    (void)hp;
#endif
}

/// Does what `validateNurseryHPtr` does, for an `HPointer` given as its 64-bit word.
inline void validateNurseryHPtrBits(uint64_t bits) {
#if ECO_HEAP_VALIDATE
    HPointer hp;
    std::memcpy(&hp, &bits, sizeof(hp));
    validateNurseryHPtr(hp);
#else
    (void)bits;
#endif
}

// ============================================================================
// Primitive Allocation
// ============================================================================

/// Allocates a boxed Int holding `value`. A GC point.
///
/// Aborts, in every build with `ECO_FORBID_PRIMITIVE_BOXES`, which is the default, unless the process has permitted
/// such boxes (`eco_primitive_boxes_permitted`). A kernel should store the Int raw, in a slot of kind 1.
inline HPointer allocInt(i64 value) {
    ElmInt* obj = static_cast<ElmInt*>(
        eco_alloc_with_roots(Tag_Int, sizeof(ElmInt), nullptr, 0, 0));
    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Int);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Int);
    obj->value = value;
    return Allocator::instance().wrap(obj);
}

/// Allocates a boxed Float holding `value`, under the same check as `allocInt`. A GC point.
inline HPointer allocFloat(f64 value) {
    ElmFloat* obj = static_cast<ElmFloat*>(
        eco_alloc_with_roots(Tag_Float, sizeof(ElmFloat), nullptr, 0, 0));
    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Float);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Float);
    obj->value = value;
    return Allocator::instance().wrap(obj);
}

/// Allocates a boxed Char holding `value`, one Unicode code point, under the same check as `allocInt`. A GC point.
inline HPointer allocChar(u32 value) {
    ElmChar* obj = static_cast<ElmChar*>(
        eco_alloc_with_roots(Tag_Char, sizeof(ElmChar), nullptr, 0, 0));
    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Char);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Char);
    obj->value = value;
    return Allocator::instance().wrap(obj);
}

// ============================================================================
// Unboxable Helpers
// ============================================================================

/// Returns a slot value holding the raw Int `value`, for a slot of kind 1.
inline Unboxable unboxedInt(i64 value) {
    Unboxable u;
    u.i = value;
    return u;
}

/// Returns a slot value holding the raw Float `value`, for a slot of kind 2.
inline Unboxable unboxedFloat(f64 value) {
    Unboxable u;
    u.f = value;
    return u;
}

/// Returns a slot value holding the raw Char `cp`, one Unicode code point, for a slot of kind 3. Bits 32 to 63 of the
/// word are 0, as code that reads the whole word expects, so write a Char slot with this and not through
/// `Unboxable::c`.
inline Unboxable unboxedChar(u32 cp) {
    Unboxable u;
    u.i = static_cast<i64>(cp);
    return u;
}

/// Returns a slot value holding `ptr`, for a slot of kind 0. It allocates nothing and roots nothing.
inline Unboxable boxed(HPointer ptr) {
    Unboxable u;
    u.p = ptr;
    return u;
}

// ============================================================================
// String Allocation
// ============================================================================

/// Returns a String holding a copy of the `length` UTF-16 units at `chars`, or the Empty constant if `length` is 0. A
/// GC point unless `length` is 0.
///
/// A String whose object would reach the large-object threshold is made by `Allocator::allocLargeString`, as a header
/// object and a separate body that never moves. Any other is one `Tag_String` leaf.
///
/// The units are read after the last collection this can run, so `chars` must not point into the collected heap,
/// unless it points into a large body whose String or Bytes a root keeps alive. `chars` must not be null unless
/// `length` is 0. `length` must be at most `UINT32_MAX`, the most that the header can record. Nothing checks it, and
/// a greater one gives a String with a wrong length. `allocByteBuffer`, by contrast, aborts.
inline HPointer allocString(const u16* chars, size_t length) {
    if (length == 0) {
        return emptyString();
    }

    auto& allocator = Allocator::instance();
    size_t data_size = length * sizeof(u16);
    size_t total_size = flatStringByteSize(length, sizeof(u16));

    // Recorded before the large/leaf split so each call counts once whichever path it takes.
    GC_STATS_STRING_RECORD_ALLOC(total_size);

    if (total_size >= allocator.getLargeObjectThreshold()) {
        return allocator.allocLargeString(chars, length);
    }

    ElmString* str = static_cast<ElmString*>(
        eco_alloc_with_roots(Tag_String, total_size, nullptr, 0, 0));
    str->header.size = static_cast<u32>(length);
    initStringHashSlot(str);
    std::memcpy(str->chars, chars, data_size);

    return allocator.wrap(str);
}

/// A new String whose units are still to be written, and the address to write them at.
///
/// `hp` is the String. It is not rooted. The caller must write all `length` units at `chars` before the String is
/// read or Elm code can reach it.
///
/// For a leaf, `chars` points into the object and is stale after the next GC point, so the caller must write all the
/// units before one. For a large String it points into the body, which does not move, and stays good while the String
/// is reachable. For `length` 0, `hp` is the Empty constant and `chars` is null.
struct BlankString {
    HPointer hp;
    u16* chars;
    u32 length;
};

/// Allocates a String of `length` UTF-16 units and leaves them unwritten, so that a caller can write them in place
/// rather than build them elsewhere and copy them. A GC point unless `length` is 0.
///
/// The result is a leaf or a large String as for `allocString`, and `length` has the same unchecked limit.
/// `BlankString` says what the caller must do with it.
inline BlankString allocStringBlank(size_t length) {
    if (length == 0) {
        return BlankString{emptyString(), nullptr, 0};
    }

    auto& allocator = Allocator::instance();
    size_t total_size = flatStringByteSize(length, sizeof(u16));

    GC_STATS_STRING_RECORD_ALLOC(total_size);

    if (total_size >= allocator.getLargeObjectThreshold()) {
        // Without units to copy, the body is left unwritten.
        HPointer hp = allocator.allocLargeString(nullptr, length);
        void* header_obj = Allocator::resolveFast(hp);
        LargeStringHeader* lh = static_cast<LargeStringHeader*>(header_obj);
        assert(!hasExternalBody(&lh->header) && "a blank String is never external (HEAP_097)");
        return BlankString{hp, largeStringChars(lh), static_cast<u32>(length)};
    }

    ElmString* str = static_cast<ElmString*>(
        eco_alloc_with_roots(Tag_String, total_size, nullptr, 0, 0));
    str->header.size = static_cast<u32>(length);
    initStringHashSlot(str);
    HPointer hp = allocator.wrap(str);
    return BlankString{hp, str->chars, static_cast<u32>(length)};
}

/// Returns a String holding a copy of the units of `s`, as the overload above does, with the same limit on the
/// length. A GC point unless `s` is empty.
inline HPointer allocString(const std::u16string& s) {
    return allocString(reinterpret_cast<const u16*>(s.data()), s.size());
}

/// Returns a String holding the text of the UTF-8 bytes `utf8`, or the Empty constant if there is none. A GC point
/// unless the result is Empty.
///
/// Text that is all ASCII becomes one of the UTF-8 forms (`StringOps::tryMakeAsciiString`) if those are turned on.
/// Any other is decoded to UTF-16. Malformed input is not reported. A byte that cannot start a sequence is dropped,
/// and so is a value above 0x10FFFF. Continuation bytes are not checked: the low 6 bits of whatever byte is there are
/// used, or 0 past the end of the input. Overlong sequences and encoded surrogates are accepted. The result must have
/// at most `UINT32_MAX` UTF-16 units, which is not checked.
inline HPointer allocStringFromUTF8(const std::string& utf8) {
    if (utf8.empty()) {
        return emptyString();
    }

    {
        HPointer asciiOut;
        if (StringOps::tryMakeAsciiString(utf8.data(), utf8.size(), &asciiOut)) {
            return asciiOut;
        }
    }

    std::u16string utf16;
    utf16.reserve(utf8.size());

    size_t i = 0;
    while (i < utf8.size()) {
        uint32_t codepoint;
        unsigned char c = static_cast<unsigned char>(utf8[i]);

        if ((c & 0x80) == 0) {
            // 1-byte sequence (ASCII)
            codepoint = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0) {
            // 2-byte sequence
            codepoint = (c & 0x1F) << 6;
            if (i + 1 < utf8.size()) {
                codepoint |= (utf8[i + 1] & 0x3F);
            }
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            // 3-byte sequence
            codepoint = (c & 0x0F) << 12;
            if (i + 1 < utf8.size()) codepoint |= (utf8[i + 1] & 0x3F) << 6;
            if (i + 2 < utf8.size()) codepoint |= (utf8[i + 2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            // 4-byte sequence (produces surrogate pair)
            codepoint = (c & 0x07) << 18;
            if (i + 1 < utf8.size()) codepoint |= (utf8[i + 1] & 0x3F) << 12;
            if (i + 2 < utf8.size()) codepoint |= (utf8[i + 2] & 0x3F) << 6;
            if (i + 3 < utf8.size()) codepoint |= (utf8[i + 3] & 0x3F);
            i += 4;
        } else {
            i += 1;
            continue;
        }

        if (codepoint <= 0xFFFF) {
            utf16.push_back(static_cast<char16_t>(codepoint));
        } else if (codepoint <= 0x10FFFF) {
            codepoint -= 0x10000;
            utf16.push_back(static_cast<char16_t>(0xD800 | (codepoint >> 10)));
            utf16.push_back(static_cast<char16_t>(0xDC00 | (codepoint & 0x3FF)));
        }
    }

    return allocString(utf16);
}

/// Returns the length in UTF-16 units of the String object `str`, which may have any of the six String forms, or 0 if
/// `str` is null. The type is not checked.
inline size_t stringLength(void* str) {
    if (!str) return 0;
    return static_cast<Header*>(str)->size;
}

/// Returns the UTF-16 units of the String object `str`, which must be a `Tag_String` leaf or a
/// `Tag_LargeStringHeader` (asserted) and not null. The other forms are read through `StringOps`.
///
/// For a leaf the pointer is into `str` and is stale after a GC point. For a large String it is into the body, and
/// stays good while the String is reachable.
inline const u16* stringData(void* str) {
    Header* hdr = static_cast<Header*>(str);
    if (hdr->tag == Tag_LargeStringHeader) {
        return largeStringChars(static_cast<LargeStringHeader*>(str));
    }
    assert(hdr->tag == Tag_String && "stringData() requires a flat Tag_String leaf or Tag_LargeStringHeader");
    ElmString* s = static_cast<ElmString*>(str);
    return s->chars;
}

// ============================================================================
// List Allocation
// ============================================================================

/// Returns the list `head :: tail`, as one list cell. `head_kind` is the slot kind of `head` and must be at most 3. A
/// GC point.
///
/// In `ECO_HEAP_VALIDATE` builds a boxed Int, Float or Char as `head` aborts, as `validateListSlotKind` describes,
/// with a message that names the line of the call.
inline HPointer cons(Unboxable head, HPointer tail, u8 head_kind ECO_G1_SITE_PARAM) {
    validateListSlotKind(head, head_kind ECO_G1_SITE);
    if (__builtin_expect(eco_g_cons_sites, 0))
        eco_cons_site_tally(__builtin_return_address(0));
    uint64_t roots[2] = { static_cast<uint64_t>(head.i), 0 };
    std::memcpy(&roots[1], &tail, sizeof(tail));
    uint64_t mask = (head_kind == 0) ? 0x3 : 0x2;

    Cons* cell = static_cast<Cons*>(
        eco_alloc_with_roots(Tag_Cons, sizeof(Cons), roots, 2, mask));
    cell->header.size = 0;
    cell->header.unboxed = head_kind & 0x3;
    cell->head.i = static_cast<i64>(roots[0]);
    std::memcpy(&cell->tail, &roots[1], sizeof(cell->tail));
    return Allocator::instance().wrap(cell);
}

/// Returns `head :: tail` as the overload above does, with a boxed `head` if `head_is_boxed` is true and otherwise an
/// Int. A GC point. A Float or Char head needs the overload that takes a kind.
inline HPointer cons(Unboxable head, HPointer tail, bool head_is_boxed ECO_G1_SITE_PARAM) {
    return cons(head, tail, static_cast<u8>(head_is_boxed ? 0 : 1) ECO_G1_SITE);
}

// ============================================================================
// Chunked-list allocation
// ============================================================================
//
// A list is a chain of nodes of two kinds, which may be mixed. A list cell (`Cons`) holds one element. A chunk view
// (`ConsChunk`) stands for a run of elements in a list backing (`ListBacking`), a block of element slots of one kind.
// `ConsChunk` says how the run follows from the view's fields.
//
// `cons` always makes a list cell. `listFromPointers`, `listFromInts` and `listFromUnboxables` may make chunk views,
// and do so only when `eco_g_list_chunks` is set.

/// Allocates a list backing with room for `capacity` elements of the slot kind in the low 2 bits of `elem_kind`. A GC
/// point.
///
/// The slots of a boxed backing are null, so a collection that runs before they are filled is harmless. The backing
/// is not a builder, so a caller that fills it after a GC point must make it one first. The slots of any other
/// backing are left unwritten, which does the collector no harm.
inline HPointer listBacking(u32 capacity, u8 elem_kind) {
    size_t size = sizeof(ListBacking) + capacity * sizeof(Unboxable);
    ListBacking* lb = static_cast<ListBacking*>(
        eco_alloc_with_roots(Tag_ListBacking, size, nullptr, 0, 0));
    lb->header.size = capacity;
    lb->header.unboxed = elem_kind & 0x3;
    lb->hd = 0;
    lb->_pad = 0;
    if ((elem_kind & 0x3) == 0) {
        std::memset(lb->elems, 0, capacity * sizeof(Unboxable));
    }
    return Allocator::instance().wrap(lb);
}

/// Allocates a chunk view (`ConsChunk`) whose run starts at element `offset` of `backing`, with the list `next` after
/// the run. A GC point.
///
/// `len` is the length of the whole list that the view starts, `next` included. The low 2 bits of `elem_kind` must be
/// the slot kind of the backing. The rules that `ConsChunk` states relate these arguments, and nothing here checks
/// them.
inline HPointer consChunkView(HPointer backing, u32 offset, u32 len,
                              HPointer next, u8 elem_kind) {
    uint64_t roots[2];
    std::memcpy(&roots[0], &backing, sizeof(backing));
    std::memcpy(&roots[1], &next, sizeof(next));
    ConsChunk* cv = static_cast<ConsChunk*>(
        eco_alloc_with_roots(Tag_ConsChunk, sizeof(ConsChunk), roots, 2, 0x3));
    cv->header.size = 0;
    cv->header.unboxed = elem_kind & 0x3;
    std::memcpy(&cv->backing, &roots[0], sizeof(cv->backing));
    cv->offset = offset;
    cv->len = len;
    std::memcpy(&cv->next, &roots[1], sizeof(cv->next));
    return Allocator::instance().wrap(cv);
}

/// Returns the tail of the list `list`, or `[]` if `list` refers to an object that is not a list node. `list` must
/// not be `[]`; nothing checks it in a build without assertions.
///
/// A GC point when `list` is a chunk view with more than one element left in its run, because that tail needs a new
/// view. Otherwise the tail is the node stored after this one, and nothing is allocated.
inline HPointer listTailOf(HPointer list) {
    void* obj = Allocator::resolveFast(list);
    Header* hdr = getHeader(obj);
    if (hdr->tag == Tag_Cons) {
        return static_cast<Cons*>(obj)->tail;
    }
    if (hdr->tag == Tag_ConsChunk) {
        ConsChunk* cv = static_cast<ConsChunk*>(obj);
        ListBacking* lb = static_cast<ListBacking*>(
            Allocator::resolveFast(cv->backing));
        u32 run = lb->header.size - cv->offset;
        if (cv->len < run) run = cv->len;
        if (run <= 1) return cv->next;
        return consChunkView(cv->backing, cv->offset + 1, cv->len - 1,
                             cv->next, static_cast<u8>(hdr->unboxed & 0x3));
    }
    return listNil();
}

/// A position in a list, moving from the front, for a walk during which the code may allocate.
///
///     alloc::RootedListCursor c(list);
///     Unboxable head; u8 kind;
///     while (c.read(head, kind)) {
///         // May allocate. If `kind` is 0 and `head.p` is used after that, root it first.
///         c.advance();
///     }
///
/// The cursor roots its current node with a `StackRootGuard`, whose rules about nesting and threads apply, and it can
/// be neither copied nor moved. It does not root the elements it returns, or the start of the list. An object that is
/// not a list node ends the walk.
struct RootedListCursor {
    HPointer node;  ///< The current node. The walk is over when it is not a list node.
    u32 idx;        ///< The current element's index in the run of a chunk view; 0 in a list cell.
    Elm::StackRootGuard guard;  ///< Roots `node`.

    /// Starts at the first element of `list`.
    explicit RootedListCursor(HPointer list)
        : node(list), idx(0), guard(&node) {}

    /// Stores the current element in `head` and its slot kind in `kind`, and returns true. At the end of the list
    /// returns false and leaves both alone. A second call without an `advance` between gives the same element.
    bool read(Unboxable& head, u8& kind) {
        while (true) {
            if (isNil(node) || node.ptr_ind != 0) return false;
            void* obj = Allocator::resolveFast(node);
            Header* hdr = getHeader(obj);
            if (hdr->tag == Tag_Cons) {
                Cons* c = static_cast<Cons*>(obj);
                head = c->head;
                kind = static_cast<u8>(Elm::tupleFieldKind(hdr->unboxed, 0));
                return true;
            }
            if (hdr->tag == Tag_ConsChunk) {
                ConsChunk* cv = static_cast<ConsChunk*>(obj);
                ListBacking* lb = static_cast<ListBacking*>(
                    Allocator::resolveFast(cv->backing));
                u32 run = lb->header.size - cv->offset;
                if (cv->len < run) run = cv->len;
                if (idx >= run) {
                    node = cv->next;
                    idx = 0;
                    continue;
                }
                head = lb->elems[cv->offset + idx];
                kind = static_cast<u8>(hdr->unboxed & 0x3);
                return true;
            }
            return false;
        }
    }

    /// Moves past the current element. Each call must follow a `read` that returned true: two calls in a row can pass
    /// over only one element at the end of a run.
    void advance() {
        if (isNil(node) || node.ptr_ind != 0) return;
        void* obj = Allocator::resolveFast(node);
        Header* hdr = getHeader(obj);
        if (hdr->tag == Tag_Cons) {
            node = static_cast<Cons*>(obj)->tail;
            idx = 0;
        } else if (hdr->tag == Tag_ConsChunk) {
            ++idx;  // `read` goes on to `next` when this is past the end of the run.
        } else {
            node = listNil();
        }
    }
};

/// A position in a list, moving from the front, for a walk without a GC point.
///
/// The cursor holds a raw address in the current backing and an `HPointer` that is not rooted, so it is stale after a
/// GC point, and `reset` with a current list is then the only thing to do with it. `RootedListCursor` is for a walk
/// that allocates. An object that is not a list node ends the walk.
struct ListCursor {
    HPointer rest;      ///< The first node not yet entered. Not rooted.
    ListBacking* lb;    ///< The backing that holds the current element, in the heap; null in a list cell.
    u32 idx;            ///< The current element's index in `lb->elems`.
    u32 chunkEnd;       ///< One past the last index of the current run in `lb->elems`.
    Unboxable cellHead; ///< The current element, when a list cell holds it.
    u8 kind;            ///< The current element's slot kind.
    bool inCell;        ///< Whether a list cell holds the current element.
    bool done_;

    /// Starts at the first element of `list`.
    explicit ListCursor(HPointer list) {
        reset(list);
    }

    /// Starts again, at the first element of `list`.
    void reset(HPointer list) {
        rest = list;
        lb = nullptr;
        idx = 0;
        chunkEnd = 0;
        kind = 0;
        inCell = false;
        done_ = false;
        advanceSpine();
    }

    /// Returns whether the walk has passed the last element.
    bool done() const { return done_; }

    /// Returns the current element. The cursor must not be `done()`; nothing checks it.
    Unboxable current() const { return inCell ? cellHead : lb->elems[idx]; }
    /// Returns the slot kind of the current element. The cursor must not be `done()`.
    u8 currentKind() const { return kind; }

    /// Moves to the next element. The cursor must not be `done()`.
    void next() {
        if (inCell) {
            advanceSpine();
        } else if (idx + 1 < chunkEnd) {
            ++idx;
        } else {
            lb = nullptr;
            advanceSpine();
        }
    }

private:
    /// Enters nodes from `rest` on until one has an element, which becomes the current one, or the list ends. A view
    /// with an empty run is passed over.
    void advanceSpine() {
        inCell = false;
        while (true) {
            if (isNil(rest) || rest.ptr_ind != 0) {
                done_ = true;
                return;
            }
            void* obj = Allocator::resolveFast(rest);
            Header* hdr = getHeader(obj);
            if (hdr->tag == Tag_Cons) {
                Cons* c = static_cast<Cons*>(obj);
                cellHead = c->head;
                kind = static_cast<u8>(Elm::tupleFieldKind(hdr->unboxed, 0));
                rest = c->tail;
                inCell = true;
                return;
            }
            if (hdr->tag == Tag_ConsChunk) {
                ConsChunk* cv = static_cast<ConsChunk*>(obj);
                ListBacking* backing = static_cast<ListBacking*>(
                    Allocator::resolveFast(cv->backing));
                u32 cap = backing->header.size;
                u32 run = cap - cv->offset;
                u32 total = cv->len;
                u32 k = run < total ? run : total;
                if (k == 0) {
                    rest = cv->next;
                    continue;
                }
                lb = backing;
                idx = cv->offset;
                chunkEnd = cv->offset + k;
                kind = static_cast<u8>(hdr->unboxed & 0x3);
                rest = cv->next;
                return;
            }
            done_ = true;
            return;
        }
    }
};


/// Returns the number of elements of `list`. A chunk view records the length of the list from there on, so only the
/// list cells before the first view are walked. An object that is not a list node counts as the end.
inline u32 listLogicalLen(HPointer list) {
    u32 n = 0;
    HPointer cur = list;
    while (!isNil(cur) && cur.ptr_ind == 0) {
        void* obj = Allocator::resolveFast(cur);
        Header* hdr = getHeader(obj);
        if (hdr->tag == Tag_Cons) {
            ++n;
            cur = static_cast<Cons*>(obj)->tail;
        } else if (hdr->tag == Tag_ConsChunk) {
            return n + static_cast<ConsChunk*>(obj)->len;
        } else {
            break;
        }
    }
    return n;
}

// ============================================================================
// Chunk chains
// ============================================================================
//
// A *chunk chain* is what the functions that build a list in one go make when they use chunks: one or more chunk
// views linked by `next`, each with a backing of its own. There is more than one when the elements do not fit in a
// backing below the large-object threshold. All the backings but the last are then full.

/// Returns the most elements a backing can hold and still be smaller than the large-object threshold, so that it is
/// allocated in the nursery.
inline u32 listBackingMaxElems() {
    return static_cast<u32>(
        (Allocator::instance().getLargeObjectThreshold() - 1
         - sizeof(ListBacking)) / sizeof(Unboxable));
}

/// Returns whether a chunk chain of `n` elements is small enough to build: whether its size, estimated from above, is
/// at most a quarter of the calling thread's nursery capacity.
///
/// A chain is made of builders, which a collection keeps in the nursery, so it must leave room for everything else
/// there. A caller whose list does not fit builds it from list cells.
inline bool chunkChainFits(u32 n) {
    const size_t links = n / listBackingMaxElems() + 1;
    const size_t bytes = static_cast<size_t>(n) * sizeof(Unboxable) +
                         links * (sizeof(ListBacking) + sizeof(ConsChunk) + 16);
    return bytes * 4 <= Allocator::instance().nurseryCapacityBytes();
}

/// Declared here for the chunk chains, and defined with the other builder helpers below.
inline void mark_as_builder(Header* h);
/// Declared here for the chunk chains, and defined with the other builder helpers below.
inline void clear_builder(Header* h);

/// Allocates a chunk chain for `n` elements of slot kind `kind`, at most 3, with the list `next` after them. Returns
/// its first view, or `next` if `n` is 0. A GC point unless `n` is 0.
///
/// The elements are not written. The caller must fill all of them, with a `ListChainWriter` or a
/// `ListChainReverseWriter`, and then call `finishChunkChain(head, n)` before Elm code can reach the list. Until then
/// every view and backing of the chain is a builder. The elements of a boxed chain are null until they are written.
///
/// The caller should first ask `chunkChainFits(n)`, which is not checked here.
inline HPointer listChunkChain(u32 n, u8 kind, HPointer next) {
    if (n == 0) return next;
    u32 maxElems = listBackingMaxElems();
    HPointer chain = next;
    StackRootGuard guard(&chain);
    u32 len = isNil(next) ? 0 : listLogicalLen(next);
    u32 remaining = n;
    while (remaining > 0) {
        u32 run = remaining % maxElems;
        if (run == 0) run = maxElems;
        HPointer backing = listBacking(run, kind);
        mark_as_builder(getHeader(Allocator::resolveFast(backing)));
        len += run;
        chain = consChunkView(backing, 0, len, chain, kind);
        mark_as_builder(getHeader(Allocator::resolveFast(chain)));
        remaining -= run;
    }
    return chain;
}

/// Clears the builder bit of every view and backing of a chain, which `listChunkChain` returned as `head` for `n`
/// elements. The list after the chain is left alone. `n` must be the same number; nothing checks it.
inline void finishChunkChain(HPointer head, u32 n) {
    u32 seen = 0;
    HPointer v = head;
    while (seen < n) {
        ConsChunk* cv = static_cast<ConsChunk*>(Allocator::resolveFast(v));
        ListBacking* lb = static_cast<ListBacking*>(Allocator::resolveFast(cv->backing));
        clear_builder(getHeader(cv));
        clear_builder(getHeader(lb));
        seen += lb->header.size;
        v = cv->next;
    }
}

/// A writer that fills a new chunk chain from the first element to the last.
///
/// It holds a raw address and an `HPointer` that is not rooted, so there must be no GC point while it is in use. The
/// chain must have been made by `listChunkChain` and not yet finished.
struct ListChainWriter {
    ListBacking* lb;     ///< The backing being filled, in the heap; null before the first `put`.
    HPointer nextView;   ///< The view whose backing is filled next. Not rooted.
    u32 idx, run;        ///< The next index in `lb`, and the capacity of `lb`.

    /// Starts at the first element of the chain whose first view is `headView`.
    explicit ListChainWriter(HPointer headView)
        : lb(nullptr), nextView(headView), idx(0), run(0) {}

    /// Stores `v` as the next element. It must have the chain's slot kind, and there must be an element left to
    /// write; nothing checks either. In `ECO_HEAP_VALIDATE` builds a boxed Int, Float or Char put into a boxed chain
    /// aborts, as `validateListSlotKind` describes.
    void put(Unboxable v ECO_G1_SITE_PARAM) {
        if (idx == run) {
            ConsChunk* cv =
                static_cast<ConsChunk*>(Allocator::resolveFast(nextView));
            lb = static_cast<ListBacking*>(Allocator::resolveFast(cv->backing));
            nextView = cv->next;
            idx = 0;
            run = lb->header.size;
#if P1_CENSUS_COMPILED
            p1::noteWrite(lb, "listChainFill");
#endif
        }
        validateListSlotKind(v, static_cast<u8>(lb->header.unboxed & 0x3) ECO_G1_SITE);
        lb->elems[idx++] = v;
    }
};

/// A position in a list, moving from the last element to the first.
///
/// The constructor records every node of the list. If the walk has a GC point, the caller must first call
/// `rootNodes`. The cursor must then not be moved or destroyed, or its `nodes` changed, until the roots are popped,
/// and a copy of it is not rooted. The elements that `prev` returns are not rooted either. An object that is not a
/// list node ends the list.
struct ListBackwardCursor {
    std::vector<HPointer> nodes;  ///< The list's nodes, first to last. Roots only after `rootNodes`.
    size_t ni;                    ///< The index in `nodes` of the node being read; counts down.
    i64 idx;                      ///< The next element's index in that node's run; -1 to go to the node before.

    /// Records the nodes of `list`. The C++ memory this takes is in proportion to their number.
    explicit ListBackwardCursor(HPointer list)
        : ni(0), idx(-1) {
        HPointer cur = list;
        while (!isNil(cur) && cur.ptr_ind == 0) {
            void* obj = Allocator::resolveFast(cur);
            Header* h = getHeader(obj);
            if (h->tag == Tag_Cons) {
                nodes.push_back(cur);
                cur = static_cast<Cons*>(obj)->tail;
            } else if (h->tag == Tag_ConsChunk) {
                nodes.push_back(cur);
                cur = static_cast<ConsChunk*>(obj)->next;
            } else {
                break;
            }
        }
        ni = nodes.size();
    }

    /// Makes every recorded node a root, with one range pushed onto the calling thread's range stack. `rs` must be
    /// that thread's root set (asserted).
    ///
    /// Nothing here pops the range. The caller must take `rs.stackRangePoint()` before this call, and restore it
    /// after the walk and before the cursor is destroyed.
    void rootNodes(RootSet& rs) {
        if (!nodes.empty()) rs.pushStackRootRange(nodes.data(), nodes.size(), ~0ULL);
    }

    /// Stores the next element, going backwards, in `out` and its slot kind in `kind`, and returns true. Returns
    /// false, and leaves both alone, when no element is left.
    bool prev(Unboxable& out, u8& kind) {
        while (true) {
            if (idx < 0) {
                if (ni == 0) return false;
                --ni;
                void* obj = Allocator::resolveFast(nodes[ni]);
                Header* h = getHeader(obj);
                if (h->tag == Tag_Cons) {
                    idx = 0;
                } else {
                    ConsChunk* cv = static_cast<ConsChunk*>(obj);
                    ListBacking* lb = static_cast<ListBacking*>(
                        Allocator::resolveFast(cv->backing));
                    u32 avail = lb->header.size - cv->offset;
                    u32 run = cv->len < avail ? cv->len : avail;
                    idx = static_cast<i64>(run) - 1;
                }
                if (idx < 0) continue;
            }
            void* obj = Allocator::resolveFast(nodes[ni]);
            Header* h = getHeader(obj);
            if (h->tag == Tag_Cons) {
                Cons* c = static_cast<Cons*>(obj);
                out = c->head;
                kind = static_cast<u8>(Elm::tupleFieldKind(h->unboxed, 0));
                idx = -1;
                return true;
            }
            ConsChunk* cv = static_cast<ConsChunk*>(obj);
            ListBacking* lb =
                static_cast<ListBacking*>(Allocator::resolveFast(cv->backing));
            out = lb->elems[cv->offset + static_cast<u32>(idx)];
            kind = static_cast<u8>(h->unboxed & 0x3);
            --idx;
            return true;
        }
    }
};

/// A writer that fills a new chunk chain from the last element to the first, for code that meets the elements in the
/// reverse of list order.
///
/// It holds the raw address of every backing of the chain, so there must be no GC point while it is in use. The chain
/// must have been made by `listChunkChain` and not yet finished.
struct ListChainReverseWriter {
    std::vector<ListBacking*> chunks;  ///< The chain's backings, in the heap, first to last.
    size_t ci;                         ///< The index in `chunks` of the backing being filled; counts down.
    u32 idx;                           ///< One past the next index to fill in `chunks[ci]`.

    /// Starts at the last element of a chain, which `listChunkChain` returned as `headView` for `n` elements. `n`
    /// must be the same number, and not 0; nothing checks it.
    ListChainReverseWriter(HPointer headView, u32 n) : ci(0), idx(0) {
        u32 seen = 0;
        HPointer v = headView;
        while (seen < n) {
            ConsChunk* cv = static_cast<ConsChunk*>(Allocator::resolveFast(v));
            ListBacking* lb =
                static_cast<ListBacking*>(Allocator::resolveFast(cv->backing));
#if P1_CENSUS_COMPILED
            p1::noteWrite(lb, "listChainFill");
#endif
            chunks.push_back(lb);
            seen += lb->header.size;
            v = cv->next;
        }
        ci = chunks.size() - 1;
        idx = chunks[ci]->header.size;
    }

    /// Stores `v` as the element before the one stored last, or as the last element if it is the first call. The
    /// requirements and the check are those of `ListChainWriter::put`.
    void put(Unboxable v ECO_G1_SITE_PARAM) {
        if (idx == 0) {
            --ci;
            idx = chunks[ci]->header.size;
        }
        validateListSlotKind(v, static_cast<u8>(chunks[ci]->header.unboxed & 0x3) ECO_G1_SITE);
        chunks[ci]->elems[--idx] = v;
    }
};

/// Returns the list of the boxed values in `rooted`, from first to last, or `[]` if there are none. A GC point.
///
/// The elements are one chunk chain if `eco_g_list_chunks` is set, there are at least `LIST_CHUNK_MIN_ELEMS` of them
/// and `chunkChainFits` allows it. Otherwise they are list cells. There must be at most `UINT32_MAX` values, which is
/// not checked.
inline HPointer listFromPointers(const RootedSlots& rooted ECO_G1_SITE_PARAM) {
    HPointer result = listNil();
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(&result, 1, 1);
    const u32 n = static_cast<u32>(rooted.size());

    // The values are read only after the chain is allocated, and the fill has no GC point.
    if (eco_g_list_chunks && n >= LIST_CHUNK_MIN_ELEMS && chunkChainFits(n)) {
        HPointer head = listChunkChain(n, 0, listNil());
        ListChainWriter w(head);
        for (u32 i = 0; i < n; ++i) {
            Unboxable v;
            v.p = rooted[i];
            w.put(v ECO_G1_SITE);
        }
        finishChunkChain(head, n);
        rs.restoreStackRangePoint(saved);
        return head;
    }

    for (u32 i = n; i > 0; --i) {
        result = cons(boxed(rooted[i - 1]), result, true ECO_G1_SITE);
    }
    rs.restoreStackRangePoint(saved);
    return result;
}

/// Returns the list of the boxed values in `elements`, as the overload above does. A GC point. It roots a copy of the
/// values, so those in `elements` itself are stale afterwards.
inline HPointer listFromPointers(const std::vector<HPointer>& elements ECO_G1_SITE_PARAM) {
    RootedSlots rooted(elements.size());
    for (HPointer hp : elements) rooted.push(hp);
    return listFromPointers(rooted ECO_G1_SITE);
}

/// Returns the list of the Ints in `elements`, from first to last, or `[]` if there are none. A GC point. The form of
/// the list and the limit on the number of elements are those of `listFromPointers`.
inline HPointer listFromInts(const std::vector<i64>& elements) {
    // The elements need no roots: they are not `HPointer`s.
    if (eco_g_list_chunks && elements.size() >= LIST_CHUNK_MIN_ELEMS &&
        chunkChainFits(static_cast<u32>(elements.size()))) {
        u32 n = static_cast<u32>(elements.size());
        HPointer head = listChunkChain(n, 1, listNil());
        ListChainWriter w(head);
        for (u32 i = 0; i < n; ++i) {
            Unboxable v;
            v.i = elements[i];
            w.put(v);
        }
        finishChunkChain(head, n);
        return head;
    }
    HPointer result = listNil();
    for (auto it = elements.rbegin(); it != elements.rend(); ++it) {
        result = cons(unboxedInt(*it), result, static_cast<u8>(1));
    }
    return result;
}

/// Returns the list of the Floats in `elements`, from first to last, or `[]` if there are none. A GC point. The list
/// is always made of list cells.
inline HPointer listFromFloats(const std::vector<f64>& elements) {
    HPointer result = listNil();
    for (auto it = elements.rbegin(); it != elements.rend(); ++it) {
        result = cons(unboxedFloat(*it), result, static_cast<u8>(2));
    }
    return result;
}

/// Returns the slot kind that an `is_boxed` flag stands for: 0, boxed, if it is true, and 1, Int, if it is false. It
/// is wrong for a raw Float or Char, so where the real kind is known, use that.
inline u8 kindFromBoxedFlag(bool is_boxed) {
    return is_boxed ? static_cast<u8>(0) : static_cast<u8>(1);
}

/// Returns the list of the values in `elems`, each with its own slot kind, followed by the list `tail`. The values
/// are in the order of `elems`, or in the reverse order if `reversed` is true. A GC point unless `elems` is empty,
/// when it returns `tail`.
///
/// The values become one chunk chain under the conditions that `listFromPointers` gives, if they also have one kind.
/// Otherwise they are list cells. The limit on their number is the same.
inline HPointer listFromUnboxables(
        const RootedElems& elems,
        HPointer tail = listNil(),
        bool reversed = false ECO_G1_SITE_PARAM) {
    if (elems.empty()) return tail;

    // `elems` keeps the boxed values rooted, so only `result` needs a root of its own.
    HPointer result = tail;
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(&result, 1, 1);
    const u32 n = static_cast<u32>(elems.size());

    // The values are read only after the chain is allocated, and the fill has no GC point.
    if (eco_g_list_chunks && n >= LIST_CHUNK_MIN_ELEMS && chunkChainFits(n) && elems.uniform()) {
        u8 kind = elems.kind(0);
        HPointer head = listChunkChain(n, kind, result);
        ListChainWriter w(head);
        if (reversed) {
            for (u32 i = n; i > 0; --i) w.put(elems.get(i - 1) ECO_G1_SITE);
        } else {
            for (u32 i = 0; i < n; ++i) w.put(elems.get(i) ECO_G1_SITE);
        }
        finishChunkChain(head, n);
        rs.restoreStackRangePoint(saved);
        return head;
    }

    if (reversed) {
        for (u32 i = 0; i < n; ++i) {
            result = cons(elems.get(i), result, elems.kind(i) ECO_G1_SITE);
        }
    } else {
        for (u32 i = n; i > 0; --i) {
            result = cons(elems.get(i - 1), result, elems.kind(i - 1) ECO_G1_SITE);
        }
    }

    rs.restoreStackRangePoint(saved);
    return result;
}

/// Returns what the overload above does for the pairs in `elems`, each a value and its slot kind. A GC point unless
/// `elems` is empty. It roots a copy of the boxed values, so those in `elems` itself are stale afterwards.
inline HPointer listFromUnboxables(
        const std::vector<std::pair<Unboxable, u8>>& elems,
        HPointer tail = listNil(),
        bool reversed = false ECO_G1_SITE_PARAM) {
    if (elems.empty()) return tail;
    RootedElems rooted(elems.size());
    for (const auto& [val, kind] : elems) rooted.push(val, kind);
    return listFromUnboxables(rooted, tail, reversed ECO_G1_SITE);
}

// ============================================================================
// Tuple Allocation
// ============================================================================

/// Returns the pair `(a, b)`. Bits 0-1 of `unboxed_mask` are the slot kind of `a` and bits 2-3 that of `b`; higher
/// bits are ignored. A GC point.
inline HPointer tuple2(Unboxable a, Unboxable b, u32 unboxed_mask) {
    uint64_t roots[2] = { static_cast<uint64_t>(a.i), static_cast<uint64_t>(b.i) };
    uint64_t mask = 0;
    if (tupleFieldKind(unboxed_mask, 0) == 0) mask |= 0x1;
    if (tupleFieldKind(unboxed_mask, 1) == 0) mask |= 0x2;

    Tuple2* tuple = static_cast<Tuple2*>(
        eco_alloc_with_roots(Tag_Tuple2, sizeof(Tuple2), roots, 2, mask));
    tuple->header.unboxed = unboxed_mask & 0xF;
    tuple->a.i = static_cast<i64>(roots[0]);
    tuple->b.i = static_cast<i64>(roots[1]);
    return Allocator::instance().wrap(tuple);
}

/// Returns the triple `(a, b, c)`. Bits 0-1 of `unboxed_mask` are the slot kind of `a`, bits 2-3 that of `b` and bits
/// 4-5 that of `c`; higher bits are ignored. A GC point.
inline HPointer tuple3(Unboxable a, Unboxable b, Unboxable c, u32 unboxed_mask) {
    uint64_t roots[3] = {
        static_cast<uint64_t>(a.i),
        static_cast<uint64_t>(b.i),
        static_cast<uint64_t>(c.i),
    };
    uint64_t mask = 0;
    if (tupleFieldKind(unboxed_mask, 0) == 0) mask |= 0x1;
    if (tupleFieldKind(unboxed_mask, 1) == 0) mask |= 0x2;
    if (tupleFieldKind(unboxed_mask, 2) == 0) mask |= 0x4;

    Tuple3* tuple = static_cast<Tuple3*>(
        eco_alloc_with_roots(Tag_Tuple3, sizeof(Tuple3), roots, 3, mask));
    tuple->header.unboxed = unboxed_mask & 0x3F;
    tuple->a.i = static_cast<i64>(roots[0]);
    tuple->b.i = static_cast<i64>(roots[1]);
    tuple->c.i = static_cast<i64>(roots[2]);
    return Allocator::instance().wrap(tuple);
}

// ============================================================================
// Custom Type Allocation
// ============================================================================
//
// These functions make a value in the plain form: a `Custom`, or, for a constructor without fields, a null-cons word.
// `Nothing`, True and False are not null-cons words; `nothing`, `elmTrue` and `elmFalse` return them. Kernels
// exchange values in this form. For types that no kernel sees, the compiler may choose another, in which a value of a
// constructor with one field is that field's own word, or the word carries the constructor's index (`WORD_TAG_MASK`,
// `spareWordFor`). Nothing here makes those.

namespace detail {
/// Allocates a `Custom` or a `Record` with the fields `values`, and writes the fields and their slot kinds. A GC
/// point. The caller must set a `Custom`'s constructor. The address returned is stale after the next GC point.
///
/// `tag` must be `Tag_Custom` or `Tag_Record`, and `Obj` the type it stands for. `kindOf` is called with a field's
/// index, more than once for each field, and must return the field's slot kind, 0 to 3, the same each time. It must
/// not allocate on the Elm heap.
///
/// `values` should not be empty, because a constructor without fields and the empty record are not objects. Aborts if
/// there are more than `CUSTOM_MAX_FIELDS` or `RECORD_MAX_FIELDS` fields.
template <class Obj, class KindOf>
inline Obj* allocWideContainer(Tag tag, const std::vector<Unboxable>& values, KindOf kindOf) {
    const bool isC = tag == Tag_Custom;
    const u32 n = static_cast<u32>(values.size());
    if (n > (isC ? CUSTOM_MAX_FIELDS : RECORD_MAX_FIELDS))
        ecoFatalWideObject(isC ? "alloc::custom" : "alloc::record", n);
    const size_t total_size = wideByteSize(tag, n);
    // Up to 16 fields are copied to the C++ stack, so that most calls make no other allocation.
    uint64_t rootsInline[16];
    std::vector<uint64_t> rootsHeap;
    uint64_t* roots = rootsInline;
    if (n > 16) {
        rootsHeap.resize(n);
        roots = rootsHeap.data();
    }
    for (u32 i = 0; i < n; ++i) std::memcpy(&roots[i], &values[i], sizeof(uint64_t));
    Obj* obj;
    if (n <= 64) {
        uint64_t hptr_mask = 0;
        for (u32 i = 0; i < n; ++i) if (kindOf(i) == 0) hptr_mask |= uint64_t{1} << i;
        obj = static_cast<Obj*>(eco_alloc_with_roots(tag, total_size, n == 0 ? nullptr : roots, n, hptr_mask));
    } else {
        size_t saved = eco_gc_stack_range_point();
        pushRootsByKinds(roots, n, kindOf);
        obj = static_cast<Obj*>(eco_alloc_with_roots(tag, total_size, nullptr, 0, 0));
        eco_gc_restore_stack_range_point(saved);
    }
    assert(obj->header.size == n && obj->header.unboxed == extWords(n, isC ? CUSTOM_HDR_SLOTS : RECORD_HDR_SLOTS));
    const u32 cap = isC ? CUSTOM_HDR_SLOTS : RECORD_HDR_SLOTS;
    u64 hdrBits = 0;
    for (u32 i = 0; i < n && i < cap; ++i) hdrBits |= u64(kindOf(i) & 3u) << (2 * i);
    obj->unboxed = hdrBits;
    if (n > cap) {
        u64* ext = reinterpret_cast<u64*>(&obj->values[n]);
        // The allocation has set these words to 0.
        for (u32 i = cap; i < n; ++i) {
            const u32 r = i - cap;
            ext[r / SLOTS_PER_EXT_WORD] |= u64(kindOf(i) & 3u) << (2 * (r % SLOTS_PER_EXT_WORD));
        }
    }
    for (u32 i = 0; i < n; ++i) std::memcpy(&obj->values[i], &roots[i], sizeof(Unboxable));
    return obj;
}
} // namespace detail

/// Returns the value of constructor `ctor` with the fields `values`, whose slot kinds are `kinds`. There must be one
/// kind for each field (asserted). A GC point unless `values` is empty.
///
/// With fields, the result is a `Custom`, and more than `CUSTOM_MAX_FIELDS` of them abort. Without, it is the
/// null-cons word for `ctor`, which must be at most `NULL_CONS_MAX` (asserted). That is not the value of `Nothing`,
/// True or False.
inline HPointer custom(u16 ctor, const std::vector<Unboxable>& values, const std::vector<u8>& kinds) {
    assert(kinds.size() == values.size());
    if (values.empty()) {
        // A constructor without fields must have only one representation. Equality compares words once either side is
        // a constant, so a heap object would be unequal to the constant.
        assert(ctor <= NULL_CONS_MAX && "nullary ctor index exceeds null_cons_idx capacity");
        return hpFromBits(nullConsWordFor(ctor));
    }
    Custom* obj = detail::allocWideContainer<Custom>(
        Tag_Custom, values, [&](uint32_t i) -> uint32_t { return kinds[i] & 3u; });
    obj->ctor = ctor;
    return Allocator::instance().wrap(obj);
}

/// Returns what the overload above does, with the slot kind of field `i` in bits `2i` and `2i + 1` of `unboxed_mask`.
/// The mask covers fields 0 to 23 and must fit in 48 bits (asserted). Any further field is boxed. A GC point unless
/// `values` is empty.
inline HPointer custom(u16 ctor, const std::vector<Unboxable>& values, u64 unboxed_mask) {
    assert((unboxed_mask >> 48) == 0 && "Custom unboxed bitmap overflow (>48 bits)");
    if (values.empty()) {
        assert(ctor <= NULL_CONS_MAX && "nullary ctor index exceeds null_cons_idx capacity");
        return hpFromBits(nullConsWordFor(ctor));
    }
    Custom* obj = detail::allocWideContainer<Custom>(
        Tag_Custom, values, [&](uint32_t i) -> uint32_t {
            return i < CUSTOM_HDR_SLOTS ? kindInWord(unboxed_mask, i) : 0u;
        });
    obj->ctor = ctor;
    return Allocator::instance().wrap(obj);
}

/// Returns the value of constructor `ctor` with the one field `value`, whose slot kind is the low 2 bits of `kind`.
/// It is what `custom` returns, made without the `std::vector`s. A GC point.
inline HPointer custom1(u16 ctor, Unboxable value, u8 kind) {
    const u64 k = static_cast<u64>(kind) & 0x3;
    uint64_t root = static_cast<uint64_t>(value.i);
    Custom* obj = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, wideByteSize(Tag_Custom, 1), &root, 1, k == 0 ? 0x1 : 0x0));
    assert(obj->header.size == 1 && obj->header.unboxed == extWords(1, CUSTOM_HDR_SLOTS));
    obj->ctor = ctor;
    obj->unboxed = k;
    std::memcpy(&obj->values[0], &root, sizeof(Unboxable));
    return Allocator::instance().wrap(obj);
}

/// Returns `Just value`, where the slot kind of `value` is the low 2 bits of `kind`. A GC point.
inline HPointer justKind(Unboxable value, u8 kind) {
    return custom1(0, value, kind);
}

/// Returns `Just value`, where `value` is boxed if `is_boxed` is true and otherwise an Int. A GC point.
inline HPointer just(Unboxable value, bool is_boxed) {
    return justKind(value, static_cast<u8>(is_boxed ? 0 : 1));
}

/// Returns `Ok value`, where `value` is boxed if `is_boxed` is true and otherwise an Int. A GC point.
inline HPointer ok(Unboxable value, bool is_boxed) {
    return custom1(0, value, is_boxed ? 0 : 1);
}

/// Returns `Err value`, where `value` is boxed if `is_boxed` is true and otherwise an Int. A GC point.
inline HPointer err(Unboxable value, bool is_boxed) {
    return custom1(1, value, is_boxed ? 0 : 1);
}

// ============================================================================
// Record Allocation
// ============================================================================

/// Returns the record with the fields `values`, whose slot kinds are `kinds`, or `{}` if there are none. A GC point
/// unless `values` is empty.
///
/// The fields must be in the order that the compiler gives the record type. There must be one kind for each
/// (asserted). More than `RECORD_MAX_FIELDS` fields abort.
inline HPointer record(const std::vector<Unboxable>& values, const std::vector<u8>& kinds) {
    assert(kinds.size() == values.size());
    if (values.empty()) {
        return emptyRecord();
    }
    Record* obj = detail::allocWideContainer<Record>(
        Tag_Record, values, [&](uint32_t i) -> uint32_t { return kinds[i] & 3u; });
    return Allocator::instance().wrap(obj);
}

/// Returns what the overload above does, with the slot kind of field `i` in bits `2i` and `2i + 1` of `unboxed_mask`.
/// The mask covers fields 0 to 31. Any further field is boxed. A GC point unless `values` is empty.
inline HPointer record(const std::vector<Unboxable>& values, u64 unboxed_mask) {
    if (values.empty()) {
        return emptyRecord();
    }
    Record* obj = detail::allocWideContainer<Record>(
        Tag_Record, values, [&](uint32_t i) -> uint32_t {
            return i < RECORD_HDR_SLOTS ? kindInWord(unboxed_mask, i) : 0u;
        });
    return Allocator::instance().wrap(obj);
}

// ============================================================================
// ByteBuffer Allocation
// ============================================================================

/// Prints that a Bytes value of `length` bytes is too large, and aborts. The header records the length in 32 bits, so
/// a Bytes value has at most `UINT32_MAX` bytes.
[[noreturn]] inline void byteBufferTooLarge(size_t length) {
    std::fprintf(stderr, "eco: a Bytes value of %zu bytes exceeds the 4 GiB Bytes limit\n", length);
    std::abort();
}

/// Returns a Bytes value holding a copy of the `length` bytes at `data`, or the empty Bytes if `length` is 0. A GC
/// point unless `length` is 0. A `length` above `UINT32_MAX` aborts.
///
/// A value whose object would reach the large-object threshold is made by `Allocator::allocLargeByteBuffer`, as a
/// header object and a separate body that never moves. Any other is one `Tag_ByteBuffer`.
///
/// The bytes are read after the last collection this can run, so `data` must not point into the collected heap,
/// unless it points into a large body whose String or Bytes a root keeps alive. `data` must not be null unless
/// `length` is 0: the bytes would be zero in a large value and unwritten in a small one. Use `allocByteBufferZero` or
/// `allocByteBufferBlank`.
inline HPointer allocByteBuffer(const u8* data, size_t length) {
    if (length == 0) return emptyBytes();
    if (length > UINT32_MAX) byteBufferTooLarge(length);
    auto& allocator = Allocator::instance();
    size_t total_size = sizeof(ByteBuffer) + length;
    total_size = (total_size + 7) & ~7;

    if (total_size >= allocator.getLargeObjectThreshold()) {
        return allocator.allocLargeByteBuffer(data, length);
    }

    ByteBuffer* buf = static_cast<ByteBuffer*>(
        eco_alloc_with_roots(Tag_ByteBuffer, total_size, nullptr, 0, 0));
    buf->header.size = static_cast<u32>(length);
    if (data && length > 0) {
        std::memcpy(buf->bytes, data, length);
    }
    return allocator.wrap(buf);
}

/// A new Bytes value whose bytes are still to be written, and the address to write them at.
///
/// `hp` is the value. It is not rooted. The caller must write all `length` bytes at `bytes` before the value is read
/// or Elm code can reach it.
///
/// For a small value, `bytes` points into the object and is stale after the next GC point, so the caller must write
/// all the bytes before one. For a large value it points into the body, which does not move, and stays good while the
/// value is reachable. For `length` 0, `hp` is the empty Bytes and `bytes` is null.
struct BlankByteBuffer {
    HPointer hp;
    u8* bytes;
    u32 length;
};

/// Allocates a Bytes value of `length` bytes and leaves them unwritten, so that a caller can write them in place. A
/// GC point unless `length` is 0. A `length` above `UINT32_MAX` aborts.
///
/// The value is small or large as for `allocByteBuffer`. `BlankByteBuffer` says what the caller must do with it. In
/// `ECO_HEAP_VALIDATE` builds the bytes of a large one start as 0xD8, which helps to show any that were missed.
inline BlankByteBuffer allocByteBufferBlank(size_t length) {
    if (length == 0) return BlankByteBuffer{emptyBytes(), nullptr, 0};
    if (length > UINT32_MAX) byteBufferTooLarge(length);
    auto& allocator = Allocator::instance();

    size_t total_size = sizeof(ByteBuffer) + length;
    total_size = (total_size + 7) & ~7;

    if (total_size >= allocator.getLargeObjectThreshold()) {
        HPointer hp = allocator.allocLargeByteBuffer(nullptr, length, /*blank=*/true);
        void* header_obj = Allocator::resolveFast(hp);
        LargeByteHeader* lh = static_cast<LargeByteHeader*>(header_obj);
        assert(!hasExternalBody(&lh->header) && "a blank Bytes is never external (HEAP_097)");
        return BlankByteBuffer{hp, largeBytesData(lh), static_cast<u32>(length)};
    }

    ByteBuffer* buf = static_cast<ByteBuffer*>(
        eco_alloc_with_roots(Tag_ByteBuffer, total_size, nullptr, 0, 0));
    buf->header.size = static_cast<u32>(length);
    HPointer hp = allocator.wrap(buf);
    return BlankByteBuffer{hp, buf->bytes, static_cast<u32>(length)};
}

/// Returns a Bytes value of `length` zero bytes, or the empty Bytes if `length` is 0. A GC point unless `length` is
/// 0. A `length` above `UINT32_MAX` aborts.
inline HPointer allocByteBufferZero(size_t length) {
    if (length == 0) return emptyBytes();
    if (length > UINT32_MAX) byteBufferTooLarge(length);
    auto& allocator = Allocator::instance();
    size_t total_size = sizeof(ByteBuffer) + length;
    total_size = (total_size + 7) & ~7;

    if (total_size >= allocator.getLargeObjectThreshold()) {
        // A null `data` makes this zero the body.
        return allocator.allocLargeByteBuffer(nullptr, length);
    }

    ByteBuffer* buf = static_cast<ByteBuffer*>(
        eco_alloc_with_roots(Tag_ByteBuffer, total_size, nullptr, 0, 0));
    buf->header.size = static_cast<u32>(length);
    if (length > 0) {
        std::memset(buf->bytes, 0, length);
    }
    return allocator.wrap(buf);
}

/// Returns the length in bytes of the Bytes object `buf`, which may have any of the three Bytes forms, or 0 if `buf`
/// is null. The type is not checked.
inline size_t byteBufferLength(void* buf) {
    if (!buf) return 0;
    Header* hdr = static_cast<Header*>(buf);
    return hdr->size;
}

/// Returns the address of the first byte of the Bytes object `buf`, which may have any of the three Bytes forms, or
/// null if `buf` is null. The type is not checked.
///
/// For a large value, or a slice of one, the address is in the body, and stays good while the value is reachable.
/// Otherwise it is in a heap object and is stale after a GC point.
inline const u8* byteBufferData(void* buf) {
    if (!buf) return nullptr;
    Header* hdr = static_cast<Header*>(buf);
    if (hdr->tag == Tag_ByteBufferSlice) {
        ElmByteBufferSlice* slc = static_cast<ElmByteBufferSlice*>(buf);
        void* base = Allocator::resolveFast(slc->base);
        // The base of a slice is never itself a slice.
        Header* basehdr = static_cast<Header*>(base);
        if (basehdr->tag == Tag_LargeByteHeader) {
            return largeBytesData(static_cast<LargeByteHeader*>(base)) + slc->offset;
        }
        ByteBuffer* b = static_cast<ByteBuffer*>(base);
        return b->bytes + slc->offset;
    }
    if (hdr->tag == Tag_LargeByteHeader) {
        return largeBytesData(static_cast<LargeByteHeader*>(buf));
    }
    ByteBuffer* b = static_cast<ByteBuffer*>(buf);
    return b->bytes;
}

// ============================================================================
// Array Allocation
// ============================================================================

/// Allocates an array with room for `capacity` elements and none in use, whose slot kind is boxed until the first
/// push sets it. A GC point.
///
/// The array is not a builder, so the caller must do all its pushes before the next GC point. If the fill may
/// allocate, use `allocArrayBuilder`. `capacity` must be at most `UINT32_MAX`, which is not checked.
inline HPointer allocArray(size_t capacity) {
    size_t total_size = sizeof(ElmArray) + capacity * sizeof(Unboxable);
    total_size = (total_size + 7) & ~7;

    ElmArray* arr = static_cast<ElmArray*>(
        eco_alloc_with_roots(Tag_Array, total_size, nullptr, 0, 0));
    arr->header.size = static_cast<u32>(capacity);
    arr->length = 0;
    arr->padding = 0;
    arr->header.unboxed = 0;
    return Allocator::instance().wrap(arr);
}

// ============================================================================
// Builder Bit Helpers
// ============================================================================
//
// The file comment says what a builder is. The bit lets code go on filling an object across GC points and calls of
// Elm code.

/// Makes the object with the header `h` a builder: sets the bit, and sets the age to 0, which a builder must have.
/// The object must be young, that is in the nursery or in the young large-object space, and must not have survived a
/// collection except as a builder. Neither is checked. `h` must not be null.
inline void mark_as_builder(Header* h) {
    h->builder = 1;
    h->age = 0;
}

/// Makes the object with the header `h` an ordinary object again, which a collection ages and may promote, and which
/// must not be written after the next collection. `h` must not be null. `ECO_HEAP_VALIDATE` builds assert that the
/// object is still young.
inline void clear_builder(Header* h) {
#if ECO_HEAP_VALIDATE
    assert((Allocator::instance().isInNursery(h) ||
            Allocator::instance().getCurrentThreadHeap()->getOldGen().isYoungLarge(h)) &&
           "HEAP_BUILDER_001: clear_builder on non-nursery object");
#endif
    h->builder = 0;
}

/// A scope in which an object is a builder. The destructor clears the bit, so that no way out of the code that fills
/// the object can leave it set.
///
/// The guard keeps the address of the caller's `HPointer` variable, and finds the object through it again when it
/// clears the bit, because a collection may have moved the object. So the variable must be rooted if the scope has a
/// GC point, must go on naming the same object, and must outlive the guard. The destructor must run before Elm code
/// can reach the object, or `clear` must be called. A guard can be neither copied nor moved.
class BuilderGuard {
public:
    /// Makes the object that `*hp` names a builder. `hp` must not be null, and `*hp` must refer to an object that
    /// `mark_as_builder` accepts, not be a constant.
    explicit BuilderGuard(HPointer* hp) : hp_(hp), active_(true) {
        void* obj = Allocator::resolveFast(*hp_);
        assert(obj && "BuilderGuard: object must resolve at construction");
        mark_as_builder(static_cast<Header*>(obj));
    }

    BuilderGuard(const BuilderGuard&) = delete;
    BuilderGuard& operator=(const BuilderGuard&) = delete;

    /// Clears the bit now, for code that hands the object on before the guard ends. The destructor then does nothing,
    /// and nor does a second call.
    void clear() {
        if (!active_) return;
        active_ = false;
        void* obj = Allocator::resolveFast(*hp_);
        clear_builder(static_cast<Header*>(obj));
    }

    /// Clears the bit, unless `clear` has done so.
    ~BuilderGuard() { clear(); }

private:
    HPointer* hp_;   ///< The caller's variable, which names the object. Not null, and must outlive the guard.
    bool active_;    ///< Whether the bit has yet to be cleared.
};

/// Allocates an array as `allocArray` does and makes it a builder, for a fill that may allocate or call Elm code. A
/// GC point.
///
/// The result is not rooted. The caller must clear the bit, with a `BuilderGuard` or `clear_builder`, before Elm code
/// can reach the array.
inline HPointer allocArrayBuilder(size_t capacity) {
    HPointer hp = allocArray(capacity);
    void* obj = Allocator::resolveFast(hp);
    assert(obj && "allocArrayBuilder: array allocation resolved to null");
    mark_as_builder(static_cast<Header*>(obj));
    return hp;
}

/// Returns an array of the boxed values in `elements`, in order. A GC point. It roots a copy of the values, so those
/// in `elements` itself are stale afterwards. There must be at most `UINT32_MAX` of them, which is not checked.
inline HPointer arrayFromPointers(const std::vector<HPointer>& elements) {
    size_t capacity = elements.size();
    size_t total_size = sizeof(ElmArray) + capacity * sizeof(Unboxable);
    total_size = (total_size + 7) & ~7;

    // `eco_alloc_with_roots` takes at most 64 roots, so the copy is rooted here instead.
    std::vector<HPointer> rooted = elements;
    Elm::StackRootRangeGuard guard(rooted.data(), rooted.size(), ~uint64_t{0});

    ElmArray* arr = static_cast<ElmArray*>(
        eco_alloc_with_roots(Tag_Array, total_size, nullptr, 0, 0));
    arr->header.size = static_cast<u32>(capacity);
    arr->length = static_cast<u32>(rooted.size());
    arr->padding = 0;
    arr->header.unboxed = 0;
    for (size_t i = 0; i < rooted.size(); ++i) {
        arr->elements[i].p = rooted[i];
    }
#if ECO_HEAP_VALIDATE
    for (size_t i = 0; i < rooted.size(); ++i)
        validateNurseryHPtr(arr->elements[i].p);
#endif
    return Allocator::instance().wrap(arr);
}

/// Returns an array of the raw Ints in `elements`, in order. A GC point. There must be at most `UINT32_MAX` of them,
/// which is not checked.
inline HPointer arrayFromInts(const std::vector<i64>& elements) {
    size_t capacity = elements.size();
    size_t total_size = sizeof(ElmArray) + capacity * sizeof(Unboxable);
    total_size = (total_size + 7) & ~7;

    ElmArray* arr = static_cast<ElmArray*>(
        eco_alloc_with_roots(Tag_Array, total_size, nullptr, 0, 0));
    arr->header.size = static_cast<u32>(capacity);
    arr->length = static_cast<u32>(elements.size());
    arr->header.unboxed = 1;  // Int
    arr->padding = 0;
    for (size_t i = 0; i < elements.size(); ++i) {
        arr->elements[i].i = elements[i];
    }
    return Allocator::instance().wrap(arr);
}

/// Returns the number of elements in use in the array object `arr`.
inline size_t arrayLength(void* arr) {
    ElmArray* a = static_cast<ElmArray*>(arr);
    return a->length;
}

/// Returns the number of elements that the array object `arr` has room for.
inline size_t arrayCapacity(void* arr) {
    ElmArray* a = static_cast<ElmArray*>(arr);
    return a->header.size;
}

/// Appends `value` to the array object `arr` and returns true, or returns false and changes nothing if the array is
/// full.
///
/// All the elements of an array have one slot kind. The first push sets it, to boxed if `is_boxed` is true and
/// otherwise to Int. A later push must agree with it, which is not checked. A boxed Int, Float or Char must not be
/// stored in a boxed array. This function does not check that; `arrayPushConverted` unboxes one.
///
/// `arr` must be a builder or must not have survived a collection. Only a build with the write census (P1Census.hpp)
/// can detect a breach.
inline bool arrayPush(void* arr, Unboxable value, bool is_boxed) {
    ElmArray* a = static_cast<ElmArray*>(arr);
    if (a->length >= a->header.size) {
        return false;
    }
#if P1_CENSUS_COMPILED
    p1::noteWrite(arr, "arrayPush");
#endif

    if (is_boxed) validateNurseryHPtr(value.p);

    size_t idx = a->length;
    a->elements[idx] = value;

    if (idx == 0) {
        a->header.unboxed = is_boxed ? 0 : 1;
    }

    a->length++;
    return true;
}

/// Appends `value`, whose slot kind is the low 2 bits of `kind`, as `arrayPush` does and under the same rules.
inline bool arrayPushKind(void* arr, Unboxable value, u8 kind) {
    ElmArray* a = static_cast<ElmArray*>(arr);
    if (a->length >= a->header.size) return false;
#if P1_CENSUS_COMPILED
    p1::noteWrite(arr, "arrayPushKind");
#endif

    if ((kind & 0x3) == 0) validateNurseryHPtr(value.p);

    size_t idx = a->length;
    a->elements[idx] = value;
    if (idx == 0) {
        a->header.unboxed = kind & 0x3;
    }
    a->length++;
    return true;
}

/// Returns element `index` of the array object `arr`; `arrayElementKind` says which member is live. `index` must be
/// less than the length, which is not checked.
inline Unboxable arrayGet(void* arr, size_t index) {
    ElmArray* a = static_cast<ElmArray*>(arr);
    return a->elements[index];
}

/// Returns whether the elements of the array object `arr` are raw Ints, Floats or Chars. For an array that has never
/// had an element this is normally false, and says nothing about later ones.
inline bool arrayIsUnboxed(void* arr) {
    ElmArray* a = static_cast<ElmArray*>(arr);
    return (a->header.unboxed & 0x3) != 0;
}

/// Returns the slot kind that every element of the array object `arr` has. For an array that has never had an element
/// it is normally 0.
inline u32 arrayElementKind(void* arr) {
    ElmArray* a = static_cast<ElmArray*>(arr);
    return a->header.unboxed & 0x3;
}

// ============================================================================
// Closure Allocation
// ============================================================================

/// Allocates a closure over `evaluator`, a function that takes `max_values` arguments, with no argument applied yet.
/// A GC point. Aborts if `max_values` is above `CLOSURE_MAX_ARITY`.
///
/// The low 2 bits of `result_kind` say what `evaluator` returns: 0 an `HPointer` word, 1 an Int, 2 a Float, 3 a Char.
/// It must be right, because a caller calls `evaluator` through a function type chosen by it. `evaluator` must not be
/// null if the closure is ever called.
///
/// Every parameter starts as boxed, and is then passed to `evaluator` as an `HPointer` word. `closureCapture` applies
/// the first arguments and `setClosureParamKind` makes a later parameter raw. Their comments say until when they may
/// be used.
inline HPointer allocClosureK(EvalFunction evaluator, u32 max_values,
                               u8 result_kind) {
    if (max_values > CLOSURE_MAX_ARITY) {
        std::fprintf(stderr, "[eco] FATAL: allocClosureK: closure arity %u exceeds %u\n",
                     max_values, CLOSURE_MAX_ARITY);
        std::abort();
    }
    // The extension kind words follow the value slots.
    const u32 K = extWords(max_values, CLOSURE_HDR_SLOTS);
    size_t total_size = sizeof(Closure) + (static_cast<size_t>(max_values) + K) * sizeof(Unboxable);

    Closure* cl = static_cast<Closure*>(
        eco_alloc_with_roots(Tag_Closure, total_size, nullptr, 0, 0));
    cl->header.size = max_values + K;
    cl->n_values = 0;
    cl->max_values = max_values;
    cl->result_kind = result_kind & 0x3;
    cl->unboxed = 0;
    cl->evaluator = ecoDescForKernelEvaluator(evaluator, max_values, result_kind);
    // Zero means boxed. `closureCapture` never writes these words.
    u64* ext = reinterpret_cast<u64*>(&cl->values[max_values]);
    for (u32 j = 0; j < K; ++j) ext[j] = 0;
#if ECO_HEAP_VALIDATE
    assert(cl->evaluator->stage_arity == max_values &&
           "allocClosureK: max_values != evaluator->stage_arity");
#endif
    return Allocator::instance().wrap(cl);
}

/// Allocates a closure as `allocClosureK` does, for an `evaluator` that returns an `HPointer` word. A GC point.
inline HPointer allocClosure(EvalFunction evaluator, u32 max_values) {
    return allocClosureK(evaluator, max_values, /*result_kind=*/0);
}

/// Sets the slot kind, 0 to 3, of the parameter at `slot` of the closure object `closure`, which has no argument
/// there yet. An Int, Float or Char applied there later then reaches the evaluator raw, so the evaluator must expect
/// it. Without this it would have to be boxed, which aborts wherever `allocInt` does.
///
/// Aborts, in every build, if the slot has an argument already, or is not below `max_values` and below
/// `CLOSURE_HDR_SLOTS`, or if `kind` is above 3. An argument that `closureCapture` puts in the slot afterwards must
/// be of the kind set here. A boxed one does not reset it, so the collector would not follow the reference.
/// `ECO_HEAP_VALIDATE` builds abort at the capture.
///
/// `closure` must be a builder or must not have survived a collection. Only a build with the write census can detect
/// a breach.
inline void setClosureParamKind(void* closure, u32 slot, u8 kind) {
    Closure* cl = static_cast<Closure*>(closure);
    if (slot < cl->n_values || slot >= cl->max_values || slot >= CLOSURE_HDR_SLOTS || kind > 3) {
        std::fprintf(stderr, "[eco] FATAL: setClosureParamKind: slot %u kind %u of a closure with %u of %u filled\n",
                     slot, static_cast<unsigned>(kind), cl->n_values, cl->max_values);
        std::abort();
    }
#if P1_CENSUS_COMPILED
    p1::noteWrite(closure, "setClosureParamKind");
#endif
    cl->unboxed = bitmapSetKind(cl->unboxed, slot, static_cast<u64>(kind));
}

/// Applies `value`, of kind `kind`, as the next argument of the closure object `closure` and returns true, or returns
/// false and changes nothing if it has `max_values` arguments already.
///
/// An Int, Float or Char aborts, in every build, at a slot not below `CLOSURE_HDR_SLOTS`, because this function
/// records kinds only for the slots before that. `kind` must be the kind in which the evaluator expects the argument,
/// which is not checked.
///
/// `closure` must be a builder or must not have survived a collection. Only a build with the write census can detect
/// a breach.
inline bool closureCapture(void* closure, Unboxable value, ParamKind kind) {
    Closure* cl = static_cast<Closure*>(closure);
    if (cl->n_values >= cl->max_values) {
        return false;
    }
#if P1_CENSUS_COMPILED
    p1::noteWrite(closure, "closureCapture");
#endif

    if (kind == PK_Boxed) validateNurseryHPtr(value.p);

    size_t idx = cl->n_values;
    if (kind != PK_Boxed && idx >= CLOSURE_HDR_SLOTS) {
        // The slot would read as boxed, and the collector would follow the number as a reference.
        std::fprintf(stderr, "[eco] FATAL: closureCapture of a typed value at slot %zu "
                             "(inline kinds cover %u)\n", idx, CLOSURE_HDR_SLOTS);
        std::abort();
    }
    cl->values[idx] = value;
    if (kind != PK_Boxed) {
        cl->unboxed = bitmapSetKind(cl->unboxed, static_cast<unsigned>(idx),
                                    static_cast<u64>(kind));
    }

    cl->n_values++;

#if ECO_HEAP_VALIDATE
    // This fails for a boxed value in a slot that `setClosureParamKind` had made raw.
    {
        u64 stored = closureSlotKind(cl, static_cast<u32>(idx));
        u64 expected = (kind == PK_Boxed) ? 0ULL : static_cast<u64>(kind);
        if (stored != expected) {
            std::fprintf(stderr,
                "[heap-validate] closureCapture bitmap mismatch: closure=%p "
                "idx=%zu expected_kind=%llu stored_kind=%llu unboxed=0x%llx\n",
                closure, idx,
                (unsigned long long)expected, (unsigned long long)stored,
                (unsigned long long)cl->unboxed);
            std::fflush(stderr);
            std::abort();
        }
    }
#endif

    return true;
}

/// Applies `value` as the overload above does, as a boxed value if `is_boxed` is true and otherwise as an Int.
inline bool closureCapture(void* closure, Unboxable value, bool is_boxed) {
    return closureCapture(closure, value, is_boxed ? PK_Boxed : PK_Int);
}

/// Returns `v`, whose slot kind is `kind`, as an `HPointer`. A boxed value is returned as it is.
///
/// For an Int, Float or Char it makes a boxed one, which is a GC point, and which aborts wherever `allocInt` does. So
/// by default a program can call this only with boxed values. A `kind` above 3 is taken as boxed.
inline HPointer boxElement(Unboxable v, u32 kind) {
    switch (kind) {
        case 1: return allocInt(v.i);
        case 2: return allocFloat(v.f);
        case 3: return allocChar(v.c);
        default: return v.p;
    }
}

/// Returns the slot kind in which an array or list must store `v`, which has the slot kind `srcKind`.
///
/// A raw value keeps its kind. For a boxed Int, Float or Char it is the kind of the raw value, 1, 2 or 3, and for any
/// other boxed value 0. `v` must not be the null word if it is boxed.
inline u8 arrayKindOf(Unboxable v, u8 srcKind) {
    if (srcKind != 0) return srcKind & 0x3;
    void* obj = resolveOrNull(v.p);
    if (!obj) return 0;
    switch (getHeader(obj)->tag) {
        case Tag_Int: return 1;
        case Tag_Float: return 2;
        case Tag_Char: return 3;
        default: return 0;
    }
}

/// Returns `v`, which has the slot kind `srcKind`, as a value of the slot kind `dstKind`.
///
/// If the kinds are equal, it is `v` itself, even when `v` is a boxed Int, Float or Char. Otherwise `v` must be a
/// boxed Int, Float or Char of the kind `dstKind`, and the result is its raw value. Assertions check that. In a build
/// without them, the result for any other value is undefined.
inline Unboxable convertToKind(Unboxable v, u8 srcKind, u8 dstKind) {
    srcKind &= 0x3;
    dstKind &= 0x3;
    if (srcKind == dstKind) return v;
    assert(srcKind == 0 && "convertToKind: a raw primitive into a slot of another kind (HEAP_046)");
    void* obj = resolveOrNull(v.p);
    assert(obj && "convertToKind: a primitive slot wanted, the value is an embedded constant");
    Unboxable u;
    switch (dstKind) {
        case 1:
            assert(getHeader(obj)->tag == Tag_Int && "convertToKind: Int slot wanted, value is not an Int");
            u.i = static_cast<ElmInt*>(obj)->value;
            return u;
        case 2:
            assert(getHeader(obj)->tag == Tag_Float && "convertToKind: Float slot wanted, value is not a Float");
            u.f = static_cast<ElmFloat*>(obj)->value;
            return u;
        default:
            assert(getHeader(obj)->tag == Tag_Char && "convertToKind: Char slot wanted, value is not a Char");
            return unboxedChar(static_cast<ElmChar*>(obj)->value);
    }
}

/// Appends `v`, which has the slot kind `srcKind`, to the array object `arr`, unboxing a boxed Int, Float or Char.
/// Returns true, or returns false and stores nothing if the array is full.
///
/// The first element sets the array's slot kind, as `arrayKindOf` gives it. Later ones are converted to that kind, so
/// they must be of the same Elm type (`convertToKind`). `arr` must be a builder or must not have survived a
/// collection, as for `arrayPush`.
inline bool arrayPushConverted(void* arr, Unboxable v, u8 srcKind) {
    ElmArray* a = static_cast<ElmArray*>(arr);
    u8 kind = (a->length == 0) ? arrayKindOf(v, srcKind) : static_cast<u8>(a->header.unboxed & 0x3);
    return arrayPushKind(arr, convertToKind(v, srcKind, kind), kind);
}

/// Returns the list `v :: tail`, where `v` is a boxed value of any type. A GC point.
///
/// A boxed Int, Float or Char is stored raw, as a list must hold it, and anything else as it is. It is for code that
/// does not know the element's type. Where the element is known not to be one of those three, `cons` does the same
/// without reading its header.
inline HPointer consConverted(Unboxable v, HPointer tail ECO_G1_SITE_PARAM) {
    const u8 kind = arrayKindOf(v, 0);
    return cons(convertToKind(v, 0, kind), tail, kind ECO_G1_SITE);
}

/// Aborts, in `ECO_HEAP_VALIDATE` builds, if the array object `arr` has slot kind 0 and holds a boxed Int, Float or
/// Char. The message names `where`, which must not be null. Every element is read. A `G1SyntheticHeapScope` does not
/// turn this check off. Does nothing in other builds.
inline void validateArrayKind([[maybe_unused]] const void* arr, [[maybe_unused]] const char* where) {
#if ECO_HEAP_VALIDATE
    const ElmArray* a = static_cast<const ElmArray*>(arr);
    if ((a->header.unboxed & 0x3) != 0) return;
    for (u32 i = 0; i < a->length; i++) {
        if (arrayKindOf(a->elements[i], 0) != 0) {
            std::fprintf(stderr, "HEAP_046 violation at %s: kind-0 array (length %u) holds a boxed primitive at %u\n",
                         where, a->length, i);
            std::abort();
        }
    }
#endif
}

// ============================================================================
// Task / Process / StackFrame Allocation
// ============================================================================

/// The constructor of an Elm Task, stored in `Task::ctor`. It says which other fields of the `Task` are in use.
enum TaskCtor : u16 {
    Task_Succeed  = 0,
    Task_Fail     = 1,
    Task_Binding  = 2,
    Task_AndThen  = 3,
    Task_OnError  = 4,
    Task_Receive  = 5,
};

/// The constructor index of a stack frame of an Elm process, the `Custom` that `stackFrame` makes. It is one of the
/// reserved tags that `CTOR_RESERVED_MIN` lists.
static constexpr u16 CTOR_StackFrame = 0xFFFE;
/// The constructor index of an effect router, the `Custom` that an effect manager is given to send messages through.
/// It is another of the reserved tags.
static constexpr u16 CTOR_Router     = 0xFFFC;
// 0xFFFF is `CTOR_DICT_RBNODE`, which elm-kernel defines.
static_assert(CTOR_Router != CONSTANT_TAG && CTOR_StackFrame != CONSTANT_TAG,
              "a runtime constructor tag equals CONSTANT_TAG");
static_assert(CTOR_Router != CTOR_StackFrame && CTOR_Router != 0xFFFF && CTOR_StackFrame != 0xFFFF,
              "two reserved constructor tags are equal");

/// The constructor of a node of an effect bag, the tree of commands or subscriptions that a program returns. A node
/// is a `Custom`.
enum FxBagTag : u16 {
    Fx_Leaf = 0,
    Fx_Node = 1,
    Fx_Map  = 2,
};

/// Returns a new Task with the constructor `ctor`, a `TaskCtor`, and these four fields, all boxed. A GC point. A
/// field that the constructor does not use must still hold a valid word, such as `listNil()`.
inline HPointer allocTask(u16 ctor, HPointer value, HPointer callback,
                          HPointer kill, HPointer innerTask) {
    size_t total_size = (sizeof(Task) + 7) & ~7;
    uint64_t roots[4];
    std::memcpy(&roots[0], &value, 8);
    std::memcpy(&roots[1], &callback, 8);
    std::memcpy(&roots[2], &kill, 8);
    std::memcpy(&roots[3], &innerTask, 8);
    Task* t = static_cast<Task*>(
        eco_alloc_with_roots(Tag_Task, total_size, roots, 4, 0xF));
    t->header.unboxed = 0;
    t->ctor = ctor;
    t->id = 0;
    t->padding = 0;
    std::memcpy(&t->value.p, &roots[0], 8);
    std::memcpy(&t->callback,   &roots[1], 8);
    std::memcpy(&t->kill,       &roots[2], 8);
    std::memcpy(&t->task,       &roots[3], 8);
    return Allocator::instance().wrap(t);
}

/// Returns a new Task as `allocTask` does, with a raw `value` whose slot kind is `valueKind`. A GC point.
///
/// `valueKind` must be 1, 2 or 3, which is not checked. With 0 the value would be recorded as boxed although nothing
/// here roots it.
inline HPointer allocTaskUnboxed(u16 ctor, Unboxable value, u8 valueKind,
                                 HPointer callback, HPointer kill,
                                 HPointer innerTask) {
    size_t total_size = (sizeof(Task) + 7) & ~7;
    // Slot 0 holds the raw value, so bit 0 of the mask is clear.
    uint64_t roots[4];
    std::memcpy(&roots[0], &value, 8);
    std::memcpy(&roots[1], &callback, 8);
    std::memcpy(&roots[2], &kill, 8);
    std::memcpy(&roots[3], &innerTask, 8);
    Task* t = static_cast<Task*>(
        eco_alloc_with_roots(Tag_Task, total_size, roots, 4, /*mask=*/0xE));
    t->header.unboxed = static_cast<u32>(valueKind & 0x3);
    t->ctor = ctor;
    t->id = 0;
    t->padding = 0;
    std::memcpy(&t->value,    &roots[0], 8);
    std::memcpy(&t->callback, &roots[1], 8);
    std::memcpy(&t->kill,     &roots[2], 8);
    std::memcpy(&t->task,     &roots[3], 8);
    return Allocator::instance().wrap(t);
}

/// Returns a new `Process` with the identifier `id` and these three fields. A GC point.
inline HPointer allocProcess(u64 id, HPointer root, HPointer stack, HPointer mailbox) {
    size_t total_size = (sizeof(Process) + 7) & ~7;
    uint64_t roots[3];
    std::memcpy(&roots[0], &root, 8);
    std::memcpy(&roots[1], &stack, 8);
    std::memcpy(&roots[2], &mailbox, 8);
    Process* p = static_cast<Process*>(
        eco_alloc_with_roots(Tag_Process, total_size, roots, 3, 0x7));
    p->id = id;
    std::memcpy(&p->root,    &roots[0], 8);
    std::memcpy(&p->stack,   &roots[1], 8);
    std::memcpy(&p->mailbox, &roots[2], 8);
    return Allocator::instance().wrap(p);
}

/// Returns a stack frame of an Elm process: a `Custom` whose fields are `expectedTag` as a raw Int, `callback`, and
/// `rest`, the frame below it. A GC point.
inline HPointer stackFrame(u64 expectedTag, HPointer callback, HPointer rest) {
    std::vector<Unboxable> fields(3);
    fields[0].i = static_cast<i64>(expectedTag);
    fields[1].p = callback;
    fields[2].p = rest;
    return custom(CTOR_StackFrame, fields, 0x1);  // Field 0 is an Int; the others are boxed.
}

// ============================================================================
// Type Checking Helpers
// ============================================================================
//
// `obj` is the address of a heap object in each of these. It must not be null, except where a comment allows it.

/// Returns the tag of `obj`.
inline Tag getTag(void* obj) {
    Header* hdr = static_cast<Header*>(obj);
    return static_cast<Tag>(hdr->tag);
}

/// Returns whether `obj` is a list cell. It is false for a chunk view, the other kind of list node.
inline bool isCons(void* obj) {
    return getTag(obj) == Tag_Cons;
}

/// Returns whether `obj` is a String, in any of the six forms.
inline bool isString(void* obj) {
    Tag t = getTag(obj);
    return t == Tag_String || t == Tag_StringSlice || t == Tag_StringRope ||
           t == Tag_LargeStringHeader ||
           t == Tag_StringUtf8View || t == Tag_StringUtf8Leaf;
}

/// Returns whether `obj` is a String of length 0, or false if `obj` is null. No such object should exist, because
/// `""` is a constant, but a comparison of Strings can use this to treat one as equal to `""`.
inline bool isZeroLengthString(void* obj) {
    return obj && isString(obj) && static_cast<Header*>(obj)->size == 0;
}

/// Returns whether `obj` is a `Tag_String` leaf, which holds its UTF-16 units itself. It is false for a large String
/// and for a UTF-8 leaf.
inline bool isStringLeaf(void* obj) {
    return getTag(obj) == Tag_String;
}


/// The bytes of a Bytes value: the address of the first, and their number.
///
/// It does not own the bytes. For a large value, or a slice of one, `data` is in the body, and stays good while the
/// value is reachable. Otherwise it is in a heap object and is stale after a GC point. For the empty Bytes `data` is
/// null and `length` is 0.
struct ByteBufferView {
    const u8* data;
    size_t length;
};

/// Returns a view of the bytes of `obj`, which must be a `Tag_ByteBuffer` or a `Tag_LargeByteHeader` and not null. A
/// slice fails an assertion; `byteBufferView` takes one. No other wrong type is noticed.
inline ByteBufferView flatBytesView(void* obj) {
    Header* hdr = static_cast<Header*>(obj);
    assert(hdr->tag != Tag_ByteBufferSlice &&
           "flatBytesView called on a Tag_ByteBufferSlice; use byteBufferView instead");
    if (hdr->tag == Tag_LargeByteHeader) {
        return ByteBufferView{largeBytesData(static_cast<LargeByteHeader*>(obj)), hdr->size};
    }
    ByteBuffer* bb = static_cast<ByteBuffer*>(obj);
    return ByteBufferView{bb->bytes, bb->header.size};
}

/// Returns a view of the bytes of the Bytes object `obj`, which may have any of the three Bytes forms, or an empty
/// view if `obj` is null. The type is not checked.
inline ByteBufferView byteBufferView(void* obj) {
    if (!obj) return ByteBufferView{nullptr, 0};
    Header* hdr = static_cast<Header*>(obj);
    if (hdr->tag == Tag_ByteBufferSlice) {
        ElmByteBufferSlice* slc = static_cast<ElmByteBufferSlice*>(obj);
        void* base = Allocator::resolveFast(slc->base);
        // The base of a slice is never itself a slice.
        return ByteBufferView{flatBytesView(base).data + slc->offset, slc->header.size};
    }
    return flatBytesView(obj);
}

/// Returns the address of the object that the Bytes value `hp` refers to, or null if it is the empty Bytes, which has
/// no object. `byteBufferView`, `byteBufferData` and `byteBufferLength` accept that null.
///
/// It does what `resolveOrNull` does, so null is the answer for any constant, and the address is stale after a GC
/// point.
inline void* resolveBytesOrNull(HPointer hp) {
    if (hp.ptr_ind != 0) return nullptr;
    return Allocator::resolveFast(hp);
}

/// The least length in bytes for which `makeByteBufferSlice` makes a slice. A shorter range is copied.
static constexpr size_t MAKE_BYTEBUFFER_SLICE_MIN_LEN = 32;

/// Returns the `length` bytes of the Bytes value `base` that start at `offset`, or the empty Bytes if `length` is 0.
/// A GC point unless `length` is 0.
///
/// From `MAKE_BYTEBUFFER_SLICE_MIN_LEN` bytes on, the result is a slice, which shares the bytes of `base` and keeps
/// them alive. A shorter one is a copy. A slice of a slice refers to the base of the first, so the base of a slice is
/// never itself a slice.
///
/// Unless `length` is 0, `base` must refer to a Bytes object, not be the empty Bytes. Nothing checks that in a build
/// without assertions. The range must lie within `base`, which is not checked.
inline HPointer makeByteBufferSlice(HPointer base, u32 offset, u32 length) {
    auto& allocator = Allocator::instance();
    if (length == 0) return emptyBytes();

    void* base_obj = Allocator::resolveFast(base);
    Header* h = static_cast<Header*>(base_obj);
    if (h->tag == Tag_ByteBufferSlice) {
        ElmByteBufferSlice* inner = static_cast<ElmByteBufferSlice*>(base_obj);
        base = inner->base;
        offset += inner->offset;
    }

    // The bytes go by way of the C++ stack, because `allocByteBuffer` reads its source only after it allocates.
    if (length < MAKE_BYTEBUFFER_SLICE_MIN_LEN) {
        void* obj = Allocator::resolveFast(base);
        const u8* src = flatBytesView(obj).data;
        u8 tmp[MAKE_BYTEBUFFER_SLICE_MIN_LEN];
        std::memcpy(tmp, src + offset, length);
        return allocByteBuffer(tmp, length);
    }

    size_t total_size = sizeof(ElmByteBufferSlice);
    total_size = (total_size + 7) & ~7;

    uint64_t roots[1];
    std::memcpy(&roots[0], &base, sizeof(base));
    ElmByteBufferSlice* slc = static_cast<ElmByteBufferSlice*>(
        eco_alloc_with_roots(Tag_ByteBufferSlice, total_size, roots, 1, 0x1));
    std::memcpy(&base, &roots[0], sizeof(base));
    slc->header.size = length;
    slc->base = base;
    slc->offset = offset;
    slc->_padding = 0;
    return allocator.wrap(slc);
}

/// The units of a String that holds them as one run of UTF-16: the address of the first, and their number.
///
/// It does not own the units. For a large String `chars` is in the body, and stays good while the String is
/// reachable. For a leaf it is in the object and is stale after a GC point.
struct U16View {
    const u16* chars;
    u32 length;
};
/// Returns a view of the units of `obj`, which must be a `Tag_String` leaf or a `Tag_LargeStringHeader` (asserted)
/// and not null. The other String forms are read through `StringOps`.
inline U16View flatStringView(void* obj) {
    Header* hdr = static_cast<Header*>(obj);
    assert((hdr->tag == Tag_String || hdr->tag == Tag_LargeStringHeader) &&
           "flatStringView requires a Tag_String leaf or a Tag_LargeStringHeader");
    return U16View{flatStringChars(obj), hdr->size};
}

/// Returns whether `obj` is a Bytes value, in any of the three forms.
inline bool isByteBuffer(void* obj) {
    Tag t = getTag(obj);
    return t == Tag_ByteBuffer || t == Tag_LargeByteHeader ||
           t == Tag_ByteBufferSlice;
}

/// Returns whether `obj` is a slice of a Bytes value.
inline bool isByteBufferSlice(void* obj) {
    return getTag(obj) == Tag_ByteBufferSlice;
}

/// Returns whether `obj` is an array.
inline bool isArray(void* obj) {
    return getTag(obj) == Tag_Array;
}

// ============================================================================
// Tensor Allocation
// ============================================================================

/// Prints that a tensor of `n` elements is over the limit, `kTensorMaxElements`, and aborts.
[[noreturn]] inline void tensorTooLarge(long long n) {
    std::fprintf(stderr, "[eco] FATAL: tensor of %lld elements exceeds the limit (HEAP_099)\n", n);
    std::fflush(stderr);
    std::abort();
}

/// Prints that `n` is not a valid value for the part of a tensor's shape or type that `what` names, and aborts.
/// `what` must not be null.
[[noreturn]] inline void tensorShapeInvalid(const char* what, long long n) {
    std::fprintf(stderr, "[eco] FATAL: tensor %s %lld is invalid (HEAP_099)\n", what, n);
    std::fflush(stderr);
    std::abort();
}

/// A new tensor whose elements are still to be written.
///
/// `hp` is the tensor. It is not rooted. `obj` is its address and `data` that of its first element, and both are
/// stale after the next GC point. The caller must write every element before one, and before the tensor is read or
/// Elm code can reach it.
struct BlankTensor {
    HPointer hp;
    ElmTensor* obj;
    u8* data;
};

/// Allocates a tensor with elements of type `dtype`, a `TensorDType`, and the `rank` dimensions at `dims`, and leaves
/// the elements unwritten. A GC point.
///
/// Aborts if `dtype` is not a `TensorDType`, if `rank` is above `kTensorMaxRank`, if a dimension is negative, or if
/// there would be more than `kTensorMaxElements` elements. A kernel that wants to report such a shape to the program
/// must check it first. `dims` may be null if `rank` is 0. It is read after the allocation, so it must not point into
/// the collected heap.
///
/// The bytes that pad the elements to a multiple of 8 are 0, so tensors with the same type, shape and element bytes
/// have the same bytes after the header.
inline BlankTensor allocTensorBlank(u8 dtype, u32 rank, const i64* dims) {
    if (dtype > TDT_Bool) tensorShapeInvalid("dtype", dtype);
    if (rank > kTensorMaxRank) tensorShapeInvalid("rank", rank);
    i64 count = 1;
    bool empty = false;
    for (u32 i = 0; i < rank; i++) {
        if (dims[i] < 0) tensorShapeInvalid("dimension", dims[i]);
        if (dims[i] == 0) empty = true;
    }
    if (empty) count = 0;
    for (u32 i = 0; i < rank && !empty; i++) {
        // A product that overflows has no value to report, so the first count past the limit stands for it.
        if (__builtin_mul_overflow(count, dims[i], &count)) tensorTooLarge(kTensorMaxElements + 1);
        if (count > kTensorMaxElements) tensorTooLarge(count);
    }
    const u64 words = tensorTailWords(static_cast<u8>(rank), count, dtype);
    const u64 bytes = sizeof(ElmTensor) + words * 8;

    ElmTensor* t = static_cast<ElmTensor*>(eco_alloc_with_roots(Tag_Tensor, bytes, nullptr, 0, 0));
    assert(t->header.tag == Tag_Tensor && t->header.size == words);
    // Zeroes the padding. This comes first, because the last word can hold `dtype` or a dimension.
    std::memset(reinterpret_cast<char*>(t) + bytes - 8, 0, 8);
    t->dtype = dtype;
    t->rank = static_cast<u8>(rank);
    t->flags = 0;
    t->reserved = 0;
    for (u32 i = 0; i < rank; i++) t->dims[i] = dims[i];
    return BlankTensor{Allocator::instance().wrap(t), t, tensorData(t)};
}

/// Returns whether `obj` is a tensor.
inline bool isTensor(void* obj) {
    return getTag(obj) == Tag_Tensor;
}

/// Returns the address of the tensor that `v` refers to. `v` must refer to a tensor (asserted), and must not be a
/// constant. The address is stale after a GC point.
inline const ElmTensor* tensorOf(HPointer v) {
    void* obj = Allocator::resolveFast(v);
    assert(getTag(obj) == Tag_Tensor && "tensorOf: not a tensor (HEAP_099)");
    return static_cast<const ElmTensor*>(obj);
}

} // namespace alloc
} // namespace Elm

#endif // ECO_HEAP_HELPERS_H
