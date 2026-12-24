// Tests of heap objects with more slots than their own kind bitmap describes.
//
// A slot's *kind* says how to read it: 0 a heap word (a *boxed* slot), 1 an Int, 2 a Float, 3 a Char. The bitmap in the
// object holds the kinds of the first 24 slots of a Custom, 32 of a Record and 20 of a Closure. The kinds of the rest
// are in *extension words* after the last slot. Code that forgets the later slots, or shifts a bitmap or a mask too far
// for them, goes wrong only on such *wide* objects. The collector then misses a reference, or takes a number for one,
// and tests on narrow objects do not show it.
//
// Each test that uses the heap starts with a fresh one. Boxed Ints serve as values that have an address and can be
// recognised. Each test opens a `G1SyntheticHeapScope`, which turns off checks for boxed Ints, Floats and Chars in
// lists, arrays, `ElmHashed` and `Dynamic` values. No test here makes one of those, so the scope has no effect. All
// tests but B7 mask and B7 equality do their work in a forked child (`runInChild`), so that a crash there does not end
// the test program. A child that reads a wrong value exits with 3.
//
// What the tests establish, by the label in their names:
//
// - B6: `alloc::closureCapture` of a raw Int at slot 25 ends the process with SIGABRT.
// - B7, mask: `pointerMaskFromKindBitmap` reports slots 32 to 39 as boxed.
// - B7, equality: two Records of 40 fields with equal contents are equal.
// - B7, captures: the boxed captures 32 to 39 of a closure keep their values through two minor collections.
// - B8: the 70 boxed fields of a Custom hold the right values when `alloc::custom` had to collect to allocate it.
// - B8b: fields 24 to 69 of a Custom of 70 keep their values through a minor collection.
// - B11: `eco_set_unboxed` on a Record ends the process with SIGABRT.
//
// The tests that fork check nothing on Windows. Outside `ECO_HEAP_VALIDATE` builds, B8 and B8b may miss a stale
// reference, because reading through the old address may still give the right value. A validate build overwrites the
// eden that a minor collection has emptied. B7 captures does not need that: in the default configuration its second
// `churn` overwrites the old copies.
//
// Among what is not tested: raw values in slots whose kinds are in the extension words, Records that differ, wide
// Records in a collection, and which check caused an abort.

#include "WideObjectPinsTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <csignal>
#include <cstring>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

#if !defined(_WIN32)
/// Runs `f` in a forked child and returns the child's exit status, or minus the signal number if a signal ended it.
///
/// The child exits with 0 when `f` returns. `f` must not throw: the exception would unwind into the test runner inside
/// the child. A failed `fork` is not detected.
template <class F> int runInChild(F f) {
    pid_t pid = fork();
    if (pid == 0) {
        f();
        _exit(0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFSIGNALED(st) ? -WTERMSIG(st) : WEXITSTATUS(st);
}
#endif

/// Serves as the evaluator of the closures made here, which are never called.
[[maybe_unused]] void* stubEval(void**) { return nullptr; }

/// Returns a slot that holds the heap word `p`.
Unboxable boxed(HPointer p) {
    Unboxable u;
    u.p = p;
    return u;
}

/// Returns a slot that holds the Int `v` raw.
Unboxable rawInt(i64 v) {
    Unboxable u;
    u.i = v;
    return u;
}

/// Returns the value of the boxed Int that `slot` refers to. The slot must hold the heap word of one.
[[maybe_unused]] i64 boxedIntValue(const Unboxable& slot) {
    return static_cast<ElmInt*>(Allocator::instance().resolve(slot.p))->value;
}

/// Allocates 100,000 boxed Ints, 16 bytes each, and keeps none.
///
/// That is about 1.6 MB, far less than the 64 MiB eden of the default configuration, so it starts no collection there.
/// Its callers run one themselves.
[[maybe_unused]] void churn() {
    for (int i = 0; i < 100000; ++i) (void)alloc::allocInt(i);
}

/// Returns `p` as the word type that the C entry points take.
HPtr toHPtr(HPointer p) {
    HPtr h;
    std::memcpy(&h.bits, &p, sizeof(h.bits));
    return h;
}

/// Checks that capturing a raw Int at slot 25 of a closure, after 25 boxed captures, ends the child with SIGABRT.
///
/// `closureCapture` records no kind for a slot from `CLOSURE_HDR_SLOTS`, 20, on. The slot would read as boxed, and the
/// collector would follow the number as a reference. The first refused slot, 20, is not tried here.
void test_b6_closure_capture_typed_beyond_slot_aborts() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        initAllocator();
        HPointer c = alloc::allocClosureK(stubEval, 30, PK_Boxed);
        for (int i = 0; i < 25; ++i) {
            HPointer v = alloc::allocInt(i);
            alloc::closureCapture(Allocator::instance().resolve(c), boxed(v), PK_Boxed);
        }
        alloc::closureCapture(Allocator::instance().resolve(c), rawInt(7), PK_Int);
    });
    TEST_ASSERT(r == -SIGABRT);
#endif
}

/// Checks the pointer mask of 40 slots of which only slot 0, an Int, is not boxed: bits 1 to 39 are set and no others.
///
/// The kind bitmap covers 32 slots. Reading a later slot's kind from it would shift by 64 or more, which is undefined.
void test_b7_pointer_mask_slots_beyond_32_boxed() { G1SyntheticHeapScope g1Synthetic;
    // Volatile, so that the compiler cannot work the mask out in advance.
    volatile u64 bm = 1;
    volatile unsigned n = 40;
    u64 m = pointerMaskFromKindBitmap(bm, n);
    TEST_ASSERT(m == ((1ULL << 40) - 2));
}

/// Checks that `Elm_Kernel_Utils_equal` returns True for two Records of 40 fields with equal contents: a raw Int, then
/// 39 boxed Ints that are separate objects in each Record.
///
/// Fields 32 to 39 have their kinds in an extension word. Read as raw, they would be unequal, because the two Records
/// hold different addresses. The test would not notice an equality that ignores those fields.
void test_b7_record_equality_slots_beyond_32() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    auto build = [] {
        std::vector<Unboxable> v(40);
        v[0] = rawInt(5);
        for (int i = 1; i < 40; ++i) v[i] = boxed(alloc::allocInt(1000 + i));
        return alloc::record(v, 1);
    };
    HPointer a = build();
    HPointer b = build();
    HPtr eq = Elm_Kernel_Utils_equal(toHPtr(a), toHPtr(b));
    TEST_ASSERT(eq.toBits() == Elm::Kernel::Export::encodeBoxedBool(true));
}

/// Checks that the boxed Ints captured at slots 32 to 39 of a closure keep their values through two minor collections.
///
/// Only the closure is rooted, so the Ints stay alive only if the collector follows those slots. Captures 0 to 31 are
/// not compared.
void test_b7_closure_captures_beyond_32_survive_minor_gc() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        auto& a = initAllocator();
        HPointer c = alloc::allocClosureK(stubEval, 40, 0);
        a.getRootSet().addRoot(&c);
        alloc::closureCapture(Allocator::instance().resolve(c), rawInt(5), PK_Int);
        for (int i = 1; i < 40; ++i) {
            HPointer v = alloc::allocInt(1000 + i);
            alloc::closureCapture(Allocator::instance().resolve(c), boxed(v), PK_Boxed);
        }
        for (int g = 0; g < 2; ++g) {
            churn();
            a.minorGC();
        }
        Closure* cl = static_cast<Closure*>(Allocator::instance().resolve(c));
        for (int i = 32; i < 40; ++i) {
            if (boxedIntValue(cl->values[i]) != 1000 + i) _exit(3);
        }
    });
    TEST_ASSERT(r == 0);
#endif
}

/// Checks that a Custom of 70 boxed fields holds the right values when the nursery had no room for it, so that
/// `alloc::custom` collected before allocating.
///
/// `custom` must root all of its field values across that collection, those from 64 on included, which do not fit a
/// 64-bit root mask. The Ints are rooted here too, so they stay alive whatever `custom` does. What a missed root leaves
/// in the Custom is a stale address.
void test_b8_custom_70_boxed_roots_every_slot() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        auto& a = initAllocator();
        std::vector<HPointer> held(70);
        for (int i = 0; i < 70; ++i) {
            held[i] = alloc::allocInt(1000 + i);
            a.getRootSet().addRoot(&held[i]);
        }
        // Use up the nursery, so that `custom` has to collect.
        while (a.allocateFast(16) != nullptr) {
        }
        std::vector<Unboxable> v(70);
        for (int i = 0; i < 70; ++i) v[i] = boxed(held[i]);
        HPointer h = alloc::custom(0, v, 0);
        Custom* obj = static_cast<Custom*>(Allocator::instance().resolve(h));
        for (int i = 0; i < 70; ++i) {
            if (boxedIntValue(obj->values[i]) != 1000 + i) _exit(3);
        }
    });
    TEST_ASSERT(r == 0);
#endif
}

/// Checks that fields 24 to 69 of a Custom of 70 boxed fields keep their values through a minor collection. Fields 0 to
/// 23 are not compared.
///
/// The Custom is made in a fresh nursery, where `alloc::custom` does not collect, so the rooting that B8 is about plays
/// no part. A failure points at the collector's scan of the fields past the Custom's own kind bitmap.
void test_b8b_custom_slots_beyond_24_survive_minor_gc() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        auto& a = initAllocator();
        std::vector<Unboxable> v(70);
        for (int i = 0; i < 70; ++i) v[i] = boxed(alloc::allocInt(1000 + i));
        HPointer h = alloc::custom(0, v, 0);
        a.getRootSet().addRoot(&h);
        churn();
        a.minorGC();
        Custom* obj = static_cast<Custom*>(Allocator::instance().resolve(h));
        for (int i = 24; i < 70; ++i) {
            if (boxedIntValue(obj->values[i]) != 1000 + i) _exit(3);
        }
    });
    TEST_ASSERT(r == 0);
#endif
}

/// Checks that `eco_set_unboxed` on a Record of two fields ends the child with SIGABRT.
///
/// A Record's kinds are in `Record::unboxed`. In `Header::unboxed`, where the function writes for a tuple or a list
/// cell, a Record keeps its number of extension words.
void test_b11_set_unboxed_on_record_aborts() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        initAllocator();
        HPointer rec = alloc::record({boxed(alloc::allocInt(1)), boxed(alloc::allocInt(2))}, 0);
        eco_set_unboxed(toHPtr(rec), 3);
    });
    TEST_ASSERT(r == -SIGABRT);
#endif
}

} // namespace

void registerWideObjectPinsTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase(
        "wide B6: closureCapture of a typed kind at slot >= 25 aborts",
        test_b6_closure_capture_typed_beyond_slot_aborts));
    suite.add(Testing::TestCase(
        "wide B7: pointerMaskFromKindBitmap treats slots >= 32 as boxed",
        test_b7_pointer_mask_slots_beyond_32_boxed));
    suite.add(Testing::TestCase(
        "wide B7: equality of 40-field records compares slots >= 32 as boxed",
        test_b7_record_equality_slots_beyond_32));
    suite.add(Testing::TestCase(
        "wide B7: boxed captures 32..39 of a 40-slot closure survive minor GCs",
        test_b7_closure_captures_beyond_32_survive_minor_gc));
    suite.add(Testing::TestCase(
        "wide B8: custom() with 70 boxed fields roots every slot on the slow path",
        test_b8_custom_70_boxed_roots_every_slot));
    suite.add(Testing::TestCase(
        "wide B8b: slots 24..69 of a 70-field Custom survive a later minor GC",
        test_b8b_custom_slots_beyond_24_survive_minor_gc));
    suite.add(Testing::TestCase(
        "wide B11: eco_set_unboxed on a Record aborts",
        test_b11_set_unboxed_on_record_aborts));
}
