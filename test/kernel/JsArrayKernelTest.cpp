// The JsArray kernel (`elm-kernel/src/core/JsArrayExports.cpp`) has paths that compiled Elm programs do not normally
// take. elm/core's `Array` masks the index of an element to the range 0 to 31, and code compiled for an array of
// Ints, Floats or Chars does not normally pass a new element boxed to `push` or `unsafeSet`. A fault in the handling
// of a huge index, or of a boxed value given to an array of raw ones, would therefore go unnoticed in tests written
// in Elm, so these tests call the functions directly.
//
// An array records one kind for all its elements: 0 for heap words, 1 for raw Ints, 2 for raw Floats, 3 for raw Chars.
// The collector follows the elements of a kind-0 array as references, and compiled code reads the elements of the
// other kinds as plain bits. So a value stored in a form that does not match the kind is a wrong value to one of them.
// A boxed Int, Float or Char is a heap object holding that one value; the kernel must store its raw value.
//
// Each case runs in its own spawned process and starts with a fresh heap. The cases hold unrooted heap words across
// allocations. That relies on the few small objects they make not causing a collection; two cases run one themselves,
// and root what they read afterwards. The first and fourth cases run the calls that could crash in a forked child. On
// Windows, which has no `fork`, those two print a line and pass without checking anything.
//
// What the tests establish, in the order in which they are registered:
//
//   - `unsafeSet` and `unsafeSet_Int` with index 2^32 + 1 on a two-element array return its two elements unchanged, so
//     the index is not cut to its low 32 bits. `unsafeGet_Int` with that index does not return element 1. Any other
//     outcome of the get passes, a crash included.
//   - The boxed `unsafeSet` on a Float or Char array keeps the kind and stores the raw value. On an array of Strings it
//     keeps kind 0 and stores the heap word.
//   - The boxed `push` on a Char or Float array keeps the kind and stores the value raw, and a Char's upper 32 bits are
//     0 even if the padding of its box is not.
//   - `elm_array_push_int` on a kind-0 array of boxed Ints either makes it an array of raw Ints or aborts.
//   - `singleton`, `push`, `elm_array_singleton_box`, `elm_array_push_box` and `initializeFromList` give an array the
//     kind of the boxed values they are given. Two of the arrays are read again after a minor collection.
//   - `unsafeInsert` and `removeIndex` give the expected arrays at the front, middle and end of an Int array and with
//     an index outside it, and leave that array as it was. Some insertions of a Float, Char or String are checked too.
//
// `ArrayMapDebugLogKindTest` in `test/elm-conformance` covers a related case from Elm: a push onto an array that
// `Array.map` made with a polymorphic function.
//
// Among what is not tested: `slice`, `appendN`, the functions that take a closure, `elm_array_push_float` and
// `elm_array_push_char` on a kind-0 array, a huge index in the Float and Char forms of `unsafeSet`, `removeIndex` on an
// empty array or on one that does not hold Ints, and the elements of the array made by `unsafeInsert` after the
// collection, where only the length and kind are checked.

#include "JsArrayKernelTest.hpp"

#include "../ForkedChild.hpp"
#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace Elm;
namespace Ex = Elm::Kernel::Export;

namespace {

// ---- Helpers --------------------------------------------------------

/// Returns `h` in the form in which kernel functions take and return Elm values.
HPtr enc(HPointer h) { return HPtr::fromBits(Ex::encode(h)); }

/// Returns the array object that `a` refers to. `a` must refer to an array. The pointer is valid until the next
/// collection.
ElmArray* arrayOf(HPtr a) { return static_cast<ElmArray*>(Ex::toPtr(a.toBits())); }

/// Returns the element kind of the array `a`: 0 heap words, 1 raw Int, 2 raw Float, 3 raw Char.
uint32_t kindOf(HPtr a) { return arrayOf(a)->header.unboxed & 0x3; }

/// Returns the heap object that `h` refers to, or null if `h` is an embedded constant. The pointer is valid until the
/// next collection.
Header* objectOf(HPtr h) { return static_cast<Header*>(Ex::toPtr(h.toBits())); }

/// Returns a new heap object holding the Int `v`.
HPtr boxedInt(int64_t v) { return enc(alloc::allocInt(v)); }
/// Returns a new heap object holding the Float `v`.
HPtr boxedFloat(double v) { return enc(alloc::allocFloat(v)); }
/// Returns a new heap object holding the Char with code point `v`.
HPtr boxedChar(uint32_t v) { return enc(alloc::allocChar(v)); }

/// Returns the kind, length and elements of the array `a` as text for a failure message, such as
/// "kind 1 len 2 [0xa,0x14]". Each element is its 64-bit word in hexadecimal, whatever the kind.
std::string describeArray(HPtr a) {
    ElmArray* arr = arrayOf(a);
    std::ostringstream os;
    os << "kind " << (arr->header.unboxed & 0x3) << " len " << arr->length << " [";
    for (uint32_t i = 0; i < arr->length; i++) {
        if (i) os << ",";
        os << "0x" << std::hex << static_cast<uint64_t>(arr->elements[i].i) << std::dec;
    }
    os << "]";
    return os.str();
}

#if !defined(_WIN32)
/// Returns how the child of `r` ended, by signal or exit status, and what it wrote to stderr, for a failure message.
std::string describeStatus(const ForkedChild::ChildResult& r) {
    std::ostringstream os;
    if (WIFSIGNALED(r.status)) os << "child signal " << WTERMSIG(r.status);
    else if (WIFEXITED(r.status)) os << "child exit " << WEXITSTATUS(r.status);
    else os << "child status " << r.status;
    if (!r.stderrText.empty()) os << ", stderr: " << r.stderrText;
    return os.str();
}
#endif

/// An index far outside every array here, whose low 32 bits are 1. Code that looks only at those bits takes it for the
/// index of the second element.
constexpr int64_t kWideIndex = (int64_t{1} << 32) + 1;
/// The exit status of a forked child that got exactly the wrong result its case looks for.
constexpr int kChildDefect = 10;
/// The exit status of a forked child that got some other unexpected result.
constexpr int kChildOther = 3;

// ---- An index above 32 bits -------------------------------------------------

/// Checks that `unsafeSet_Int` and the boxed `unsafeSet` with index 2^32 + 1 on the array [10, 20] return an array of
/// the same two elements, and that `unsafeGet_Int` with that index does not return 20, which is element 1.
///
/// Each call runs in a forked child. With only the low 32 bits checked, a set would write 32 GiB past the array, which
/// usually crashes; a write that happens to hit mapped memory goes unnoticed. For the get, every outcome but the value
/// 20 passes: with assertions on, `unsafeGet_Int` aborts at an index outside the array. Checks nothing on Windows.
void testArray01WideIndex() {
#if defined(_WIN32)
    std::cout << "  skipped on Windows (fork)\n";
#else
    initAllocator();
    HPtr arr = Elm_Kernel_JsArray_push_Int(20, Elm_Kernel_JsArray_push_Int(10, Elm_Kernel_JsArray_empty()));
    TEST_ASSERT(kindOf(arr) == 1 && arrayOf(arr)->length == 2);

    auto setScenario = [arr](bool boxedVariant) {
        return [arr, boxedVariant]() -> int {
            HPtr r = boxedVariant
                         ? Elm_Kernel_JsArray_unsafeSet(boxedInt(kWideIndex), boxedInt(7), arr)
                         : Elm_Kernel_JsArray_unsafeSet_Int(kWideIndex, 7, arr);
            ElmArray* a = arrayOf(r);
            const bool same = a->length == 2 && a->elements[0].i == 10 && a->elements[1].i == 20;
            if (!same) std::fprintf(stderr, "result %s", describeArray(r).c_str());
            return same ? 0 : kChildOther;
        };
    };
    const auto setInt = ForkedChild::runInChild(setScenario(false));
    const auto setBoxed = ForkedChild::runInChild(setScenario(true));
    const bool setIntOk = WIFEXITED(setInt.status) && WEXITSTATUS(setInt.status) == 0;
    const bool setBoxedOk = WIFEXITED(setBoxed.status) && WEXITSTATUS(setBoxed.status) == 0;

    const auto get = ForkedChild::runInChild([arr]() -> int {
        HPtr r = Elm_Kernel_JsArray_unsafeGet_Int(kWideIndex, arr);
        Header* h = objectOf(r);
        if (h && h->tag == Tag_Int && reinterpret_cast<ElmInt*>(h)->value == 20) {
            std::fprintf(stderr, "unsafeGet_Int(2^32+1) returned element 1 (20)");
            return kChildDefect;
        }
        return 0;
    });
    const bool getDefect = WIFEXITED(get.status) && WEXITSTATUS(get.status) == kChildDefect;

    const bool defect = !setIntOk || !setBoxedOk || getDefect;
    if (defect) {
        TEST_FAIL("ARRAY-01: unsafeSet_Int(2^32+1): " + describeStatus(setInt) +
                  "; unsafeSet(boxed 2^32+1): " + describeStatus(setBoxed) +
                  "; unsafeGet_Int(2^32+1): " + describeStatus(get));
    }
#endif
}

// ---- The boxed `unsafeSet` --------------------------------------------------

/// Checks that the boxed `unsafeSet` at index 0 of a Float array and of a Char array keeps the array's kind and stores
/// the raw value. Treating every boxed value as an Int, which would mark the new array as one of Ints, fails the test.
///
/// It also reads an element back with `unsafeGet`, which must return it boxed with the right type: for the Float array
/// the untouched element 1, for the Char array the new element. An array of Strings is the control: it must keep kind
/// 0 and hold the heap words of the new String at 0 and of the untouched one at 1.
void testArray02BoxedUnsafeSetKind() {
    initAllocator();
    std::ostringstream how;
    bool defect = false;

    // Float.
    {
        HPtr arr = Elm_Kernel_JsArray_push_Float(2.5, Elm_Kernel_JsArray_push_Float(1.5, Elm_Kernel_JsArray_empty()));
        TEST_ASSERT(kindOf(arr) == 2);
        HPtr r = Elm_Kernel_JsArray_unsafeSet(boxedInt(0), boxedFloat(9.25), arr);
        const uint32_t kind = kindOf(r);
        const double f0 = arrayOf(r)->elements[0].f;
        Header* g = objectOf(Elm_Kernel_JsArray_unsafeGet(boxedInt(1), r));
        const bool getOk = g && g->tag == Tag_Float && reinterpret_cast<ElmFloat*>(g)->value == 2.5;
        const bool ok = kind == 2 && f0 == 9.25 && getOk;
        defect = defect || !ok;
        how << "Float: kind " << kind << " (want 2), elements[0].f " << f0 << ", unsafeGet 1 tag "
            << (g ? static_cast<int>(g->tag) : -1) << " (want Tag_Float " << static_cast<int>(Tag_Float) << ")";
    }
    // Char.
    {
        HPtr arr = Elm_Kernel_JsArray_push_Char('y', Elm_Kernel_JsArray_push_Char('x', Elm_Kernel_JsArray_empty()));
        TEST_ASSERT(kindOf(arr) == 3);
        HPtr r = Elm_Kernel_JsArray_unsafeSet(boxedInt(0), boxedChar('z'), arr);
        const uint32_t kind = kindOf(r);
        const uint64_t w0 = static_cast<uint64_t>(arrayOf(r)->elements[0].i);
        Header* g = objectOf(Elm_Kernel_JsArray_unsafeGet(boxedInt(0), r));
        const bool getOk = g && g->tag == Tag_Char && reinterpret_cast<ElmChar*>(g)->value == 'z';
        const bool ok = kind == 3 && w0 == 'z' && getOk;
        defect = defect || !ok;
        how << "; Char: kind " << kind << " (want 3), elements[0] 0x" << std::hex << w0 << std::dec
            << ", unsafeGet 0 tag " << (g ? static_cast<int>(g->tag) : -1) << " (want Tag_Char "
            << static_cast<int>(Tag_Char) << ")";
    }
    // The control: Strings.
    {
        HPtr s1 = enc(alloc::allocString(u"one"));
        HPtr s2 = enc(alloc::allocString(u"two"));
        HPtr s3 = enc(alloc::allocString(u"three"));
        HPtr arr = elm_array_push_box(s2, elm_array_push_box(s1, Elm_Kernel_JsArray_empty()));
        TEST_ASSERT(kindOf(arr) == 0);
        HPtr r = Elm_Kernel_JsArray_unsafeSet(boxedInt(0), s3, arr);
        TEST_ASSERT(kindOf(r) == 0);
        TEST_ASSERT(Ex::encode(arrayOf(r)->elements[0].p) == s3.toBits());
        TEST_ASSERT(Ex::encode(arrayOf(r)->elements[1].p) == s2.toBits());
    }
    if (defect) TEST_FAIL("ARRAY-02: " + how.str());
}

// ---- The boxed `push` -------------------------------------------------------

/// Checks that the boxed `push` onto a Char array and onto a Float array, each of one element, keeps the array's kind,
/// and that `unsafeGet` returns the pushed value boxed with the right type. Treating every boxed value as an Int, which
/// would mark the new array as one of Ints, fails the test.
///
/// The pushed Char's object has its padding set to all ones. The upper 32 bits of the new element must still be 0, as
/// they must be for any raw Char, so copying the 64 bits after the object's header is not enough. For the Float the new
/// element's raw value is checked too.
void testArray03BoxedPushKind() {
    initAllocator();
    std::ostringstream how;
    bool defect = false;

    // Char.
    {
        HPtr arr = Elm_Kernel_JsArray_push_Char('a', Elm_Kernel_JsArray_empty());
        TEST_ASSERT(kindOf(arr) == 3);
        HPtr b = boxedChar('b');
        reinterpret_cast<ElmChar*>(objectOf(b))->padding = 0xFFFFFFFFu;
        HPtr r = Elm_Kernel_JsArray_push(b, arr);
        const uint32_t kind = kindOf(r);
        const uint64_t w1 = static_cast<uint64_t>(arrayOf(r)->elements[1].i);
        Header* g = objectOf(Elm_Kernel_JsArray_unsafeGet(boxedInt(1), r));
        const bool getOk = g && g->tag == Tag_Char && reinterpret_cast<ElmChar*>(g)->value == 'b';
        const bool ok = kind == 3 && (w1 >> 32) == 0 && getOk;
        defect = defect || !ok;
        how << "Char: kind " << kind << " (want 3), elements[1] 0x" << std::hex << w1 << std::dec
            << " (want 0x62), unsafeGet 1 tag " << (g ? static_cast<int>(g->tag) : -1);
    }
    // Float.
    {
        HPtr arr = Elm_Kernel_JsArray_push_Float(1.5, Elm_Kernel_JsArray_empty());
        TEST_ASSERT(kindOf(arr) == 2);
        HPtr r = Elm_Kernel_JsArray_push(boxedFloat(3.75), arr);
        const uint32_t kind = kindOf(r);
        const double f1 = arrayOf(r)->elements[1].f;
        Header* g = objectOf(Elm_Kernel_JsArray_unsafeGet(boxedInt(1), r));
        const bool getOk = g && g->tag == Tag_Float && reinterpret_cast<ElmFloat*>(g)->value == 3.75;
        const bool ok = kind == 2 && f1 == 3.75 && getOk;
        defect = defect || !ok;
        how << "; Float: kind " << kind << " (want 2), elements[1].f " << f1 << ", unsafeGet 1 tag "
            << (g ? static_cast<int>(g->tag) : -1);
    }
    if (defect) TEST_FAIL("ARRAY-03: " + how.str());
}

// ---- A raw push onto an array of boxed Ints ---------------------------------

/// Checks that `elm_array_push_int` of 4 onto a kind-0 array of the boxed Ints 1 and 2 either returns the kind-1 array
/// [1, 2, 4] or aborts.
///
/// Leaving the kind at 0 would be the worst result: the collector would follow the raw 4 as a reference. No kernel
/// function should build such an array, so this one is made by hand, and the conversion it tests is a safeguard. In an
/// `ECO_HEAP_VALIDATE` build the call aborts when it checks its argument. The call runs in a forked child, and any
/// abort of that child passes. Checks nothing on Windows.
void testArray05PushIntIntoBoxed() {
#if defined(_WIN32)
    std::cout << "  skipped on Windows (fork)\n";
#else
    initAllocator();
    // `arrayPush` stores a boxed Int as it is, where the kernel functions would unbox it.
    HPointer one = alloc::allocInt(1);
    HPointer two = alloc::allocInt(2);
    HPointer raw = alloc::allocArray(2);
    void* rawObj = Allocator::instance().resolve(raw);
    alloc::arrayPush(rawObj, alloc::boxed(one), true);
    alloc::arrayPush(rawObj, alloc::boxed(two), true);
    HPtr arr = enc(raw);
    TEST_ASSERT(kindOf(arr) == 0 && arrayOf(arr)->length == 2);

    const auto r = ForkedChild::runInChild([arr]() -> int {
        HPtr res = elm_array_push_int(4, arr);
        ElmArray* a = arrayOf(res);
        std::fprintf(stderr, "result %s", describeArray(res).c_str());
        if ((a->header.unboxed & 0x3) == 0 && a->length == 3 && a->elements[2].i == 4) return kChildDefect;
        if ((a->header.unboxed & 0x3) == 1 && a->length == 3 && a->elements[0].i == 1 &&
            a->elements[1].i == 2 && a->elements[2].i == 4)
            return 0;
        return kChildOther;
    });
    const bool fixedConvert = WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0;
    const bool fixedAbort = WIFSIGNALED(r.status) && WTERMSIG(r.status) == SIGABRT;
    if (!(fixedConvert || fixedAbort)) TEST_FAIL("ARRAY-05: " + describeStatus(r));
#endif
}

// ---- The kind of a new array ------------------------------------------------

/// Checks that the functions that put a boxed value into a new array give the array that value's kind: 1, 2 or 3 for an
/// Int, Float or Char, and 0 for a String.
///
/// Int, Float, Char and String are each tried with `elm_array_singleton_box`, and only an Int with `singleton`, `push`
/// and `elm_array_push_box` onto an empty array, `elm_array_push_box` onto an Int array, and `initializeFromList`.
/// These checks look at the kind and length. The elements are checked only for the last two arrays, as raw Ints, after
/// a minor collection, and the element that `elm_array_push_box` added also before it.
void testHeap046ProducersBindPrimitiveKind() {
    initAllocator();
    std::ostringstream how;
    bool defect = false;
    auto check = [&](const char* what, HPtr a, uint32_t wantKind, uint32_t wantLen) {
        const bool ok = kindOf(a) == wantKind && arrayOf(a)->length == wantLen;
        if (!ok) { defect = true; how << what << ": " << describeArray(a) << " (want kind " << wantKind << "); "; }
    };

    check("singleton_box Int", elm_array_singleton_box(boxedInt(5)), 1, 1);
    check("singleton_box Float", elm_array_singleton_box(boxedFloat(1.5)), 2, 1);
    check("singleton_box Char", elm_array_singleton_box(boxedChar('q')), 3, 1);
    check("singleton_box String", elm_array_singleton_box(enc(alloc::allocStringFromUTF8("s"))), 0, 1);
    check("JsArray.singleton Int", Elm_Kernel_JsArray_singleton(boxedInt(6)), 1, 1);
    check("JsArray.push onto empty", Elm_Kernel_JsArray_push(boxedInt(7), Elm_Kernel_JsArray_empty()), 1, 1);
    check("push_box onto empty", elm_array_push_box(boxedInt(8), Elm_Kernel_JsArray_empty()), 1, 1);

    HPtr ints = elm_array_push_int(2, elm_array_push_int(1, Elm_Kernel_JsArray_empty()));
    HPtr pushed = elm_array_push_box(boxedInt(9), ints);
    check("push_box onto kind 1", pushed, 1, 3);
    if (arrayOf(pushed)->elements[2].i != 9) { defect = true; how << "push_box element 2 not 9; "; }

    // A list must hold Ints raw, and a validate build aborts at a cell that does not. The scope turns that check off
    // while this list of boxed Ints is built, so that the unboxing in `initializeFromList` has something to unbox.
    std::vector<HPointer> heads = {alloc::allocInt(10), alloc::allocInt(11), alloc::allocInt(12)};
    HPointer list;
    {
        G1SyntheticHeapScope g1Synthetic;
        list = alloc::listFromPointers(heads);
    }
    HPtr pair = Elm_Kernel_JsArray_initializeFromList(boxedInt(8), enc(list));
    HPtr fromList = enc(static_cast<Tuple2*>(Ex::toPtr(pair.toBits()))->a.p);
    check("initializeFromList kKeep", fromList, 1, 3);

    uint64_t roots[2] = {pushed.toBits(), fromList.toBits()};
    eco_gc_add_value_root(&roots[0]);
    eco_gc_add_value_root(&roots[1]);
    eco_minor_gc();
    ElmArray* p = arrayOf(HPtr::fromBits(roots[0]));
    ElmArray* f = arrayOf(HPtr::fromBits(roots[1]));
    if (!(p->elements[0].i == 1 && p->elements[1].i == 2 && p->elements[2].i == 9)) {
        defect = true; how << "after GC push_box: " << describeArray(HPtr::fromBits(roots[0])) << "; ";
    }
    if (!(f->elements[0].i == 10 && f->elements[1].i == 11 && f->elements[2].i == 12)) {
        defect = true; how << "after GC initializeFromList: " << describeArray(HPtr::fromBits(roots[1])) << "; ";
    }
    eco_gc_remove_value_root(&roots[0]);
    eco_gc_remove_value_root(&roots[1]);
    if (defect) TEST_FAIL("HEAP_046: " + how.str());
}

// ---- `unsafeInsert` and `removeIndex` ---------------------------------------

/// Checks `unsafeInsert` and `removeIndex`, which the JsArray module of eco/system calls.
///
/// On the Int array [10, 20, 30] it checks the kind and every element of the result: of an insertion at the front, in
/// the middle and at the end, of one at an index below 0 (goes to the front) and at 2^32 + 1 (goes to the end), of the
/// removal of each element, and of a removal at 2^32 + 1 (removes nothing). The array itself must be unchanged after
/// all of them.
///
/// Inserting an Int or a Float into an empty array must give it that value's kind, a Char inserted after another must
/// be stored raw, and a String inserted before another must be stored as its heap word. Removing the only element of an
/// Int array must leave an empty array of kind 1. An array of three Strings must keep its length and kind over a minor
/// collection; its elements are not compared.
void testUnsafeInsertRemoveIndex() {
    initAllocator();
    std::ostringstream how;
    bool defect = false;
    // The raw words of `a` for kinds 1 to 3. For kind 0, the Ints its elements refer to: they must all be boxed Ints.
    auto ints = [&](HPtr a) {
        std::vector<int64_t> out;
        ElmArray* arr = arrayOf(a);
        for (uint32_t i = 0; i < arr->length; i++) {
            if ((arr->header.unboxed & 0x3) == 0)
                out.push_back(static_cast<ElmInt*>(Ex::toPtr(Ex::encode(arr->elements[i].p)))->value);
            else
                out.push_back(arr->elements[i].i);
        }
        return out;
    };
    auto expect = [&](const char* what, HPtr a, uint32_t wantKind, std::vector<int64_t> want) {
        if (kindOf(a) != wantKind || ints(a) != want) {
            defect = true;
            how << what << ": " << describeArray(a) << " (want kind " << wantKind << "); ";
        }
    };

    HPtr base = elm_array_push_int(30, elm_array_push_int(20, elm_array_push_int(10, Elm_Kernel_JsArray_empty())));
    expect("insert front", Elm_Kernel_JsArray_unsafeInsert(0, boxedInt(5), base), 1, {5, 10, 20, 30});
    expect("insert middle", Elm_Kernel_JsArray_unsafeInsert(2, boxedInt(25), base), 1, {10, 20, 25, 30});
    expect("insert end", Elm_Kernel_JsArray_unsafeInsert(3, boxedInt(35), base), 1, {10, 20, 30, 35});
    expect("insert below 0", Elm_Kernel_JsArray_unsafeInsert(-4, boxedInt(1), base), 1, {1, 10, 20, 30});
    expect("insert past end", Elm_Kernel_JsArray_unsafeInsert(kWideIndex, boxedInt(99), base), 1, {10, 20, 30, 99});
    expect("remove front", Elm_Kernel_JsArray_removeIndex(0, base), 1, {20, 30});
    expect("remove middle", Elm_Kernel_JsArray_removeIndex(1, base), 1, {10, 30});
    expect("remove end", Elm_Kernel_JsArray_removeIndex(2, base), 1, {10, 20});
    expect("remove out of range", Elm_Kernel_JsArray_removeIndex(kWideIndex, base), 1, {10, 20, 30});
    expect("input unchanged", base, 1, {10, 20, 30});

    expect("insert Int into empty", Elm_Kernel_JsArray_unsafeInsert(0, boxedInt(7), Elm_Kernel_JsArray_empty()), 1, {7});
    HPtr f = Elm_Kernel_JsArray_unsafeInsert(0, boxedFloat(2.5), Elm_Kernel_JsArray_empty());
    if (kindOf(f) != 2 || arrayOf(f)->elements[0].f != 2.5) { defect = true; how << "insert Float into empty: " << describeArray(f) << "; "; }
    HPtr c = Elm_Kernel_JsArray_unsafeInsert(1, boxedChar('x'), Elm_Kernel_JsArray_singleton_Char('a'));
    if (kindOf(c) != 3 || arrayOf(c)->length != 2 || arrayOf(c)->elements[1].c != 'x') {
        defect = true; how << "insert Char: " << describeArray(c) << "; ";
    }
    HPtr s1 = enc(alloc::allocStringFromUTF8("one"));
    HPtr s2 = enc(alloc::allocStringFromUTF8("two"));
    HPtr strs = Elm_Kernel_JsArray_unsafeInsert(0, s1, Elm_Kernel_JsArray_singleton(s2));
    if (kindOf(strs) != 0 || arrayOf(strs)->length != 2 ||
        Ex::encode(arrayOf(strs)->elements[0].p) != s1.toBits() || Ex::encode(arrayOf(strs)->elements[1].p) != s2.toBits()) {
        defect = true; how << "insert String: " << describeArray(strs) << "; ";
    }
    expect("remove only element", Elm_Kernel_JsArray_removeIndex(0, Elm_Kernel_JsArray_singleton(boxedInt(3))), 1, {});

    HPtr boxedInts = Elm_Kernel_JsArray_unsafeInsert(1, s1, strs);
    uint64_t root = boxedInts.toBits();
    eco_gc_add_value_root(&root);
    eco_minor_gc();
    ElmArray* after = arrayOf(HPtr::fromBits(root));
    if (after->length != 3 || (after->header.unboxed & 0x3) != 0) {
        defect = true; how << "after GC: " << describeArray(HPtr::fromBits(root)) << "; ";
    }
    eco_gc_remove_value_root(&root);
    if (defect) TEST_FAIL("unsafeInsert/removeIndex: " + how.str());
}
}  // namespace

void registerJsArrayKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("js-array-kernel/index-checked-on-all-64-bits", testArray01WideIndex));
    suite.add(Testing::TestCase("js-array-kernel/boxed-unsafe-set-keeps-float-char-kind", testArray02BoxedUnsafeSetKind));
    suite.add(Testing::TestCase("js-array-kernel/boxed-push-keeps-kind-and-zero-char-padding", testArray03BoxedPushKind));
    suite.add(Testing::TestCase("js-array-kernel/push-int-into-nonempty-boxed-array", testArray05PushIntIntoBoxed));
    suite.add(Testing::TestCase("js-array-kernel/producers-bind-primitive-kind", testHeap046ProducersBindPrimitiveKind));
    suite.add(Testing::TestCase("js-array-kernel/unsafe-insert-remove-index", testUnsafeInsertRemoveIndex));
}
