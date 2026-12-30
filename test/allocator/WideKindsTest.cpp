// A slot of a heap object has a kind that says how to read it: 0 for boxed, a heap word, and 1, 2 and 3 for a raw Int,
// Float and Char. An object's packed word has room for the kinds of only its first slots, 24 in a `Custom`, 32 in a
// `Record` and 20 in a `Closure`. The kinds of later slots go in extension kind words at the end of the object. Code
// that stops at the packed word, or shifts past its end, misreads the later slots or hides them from the collector,
// and small objects never show it. These tests use objects wide enough to.
//
// Two tests lay objects out by hand in ordinary memory, since the functions under test only read them. Four
// allocate on the heap, and three of those run in a forked child process, so that a crash fails one test and does not
// end the whole run. On Windows those three do nothing and pass. In a child, exit code 3 means a wrong value, and 4
// means that no minor collection was counted, which is checked in two of the tests and only with `ENABLE_GC_STATS`.
// Each test opens a `G1SyntheticHeapScope`, which turns off some slot-kind checks of `ECO_HEAP_VALIDATE` builds on the
// test's thread.
//
// What the tests establish:
//
// - `extWords` gives the right number of extension kind words for seven pairs of arguments, among them the largest
//   `Custom`, `Record` and closure.
// - `customSlotKind`, `recordSlotKind` and `closureSlotKind` read the kind of a raw Int from the packed word, and read
//   the slots after it as boxed when there is no extension kind word or it is 0.
// - The untyped printer prints fields 0, 32 and 39 of a 40-field record correctly.
// - A `ClosureKinds` copy of a 40-parameter closure has the right kinds at 0, 31 and 32, and `pushRootsByKinds` pushes
//   root ranges with the right counts and masks for 40 and for 70 slots.
// - `eco_closure_call_saturated` passes 40 arguments so that the last one is still right after minor collections
//   inside the evaluator.
// - `alloc::record` with 70 boxed fields gives a record with the right values when the nursery is full.
// - Fields 32 to 69 of such a record have the right values after a minor collection.
//
// Among what is not tested: an extension kind word that holds a raw kind, a wide `Custom` on the heap, and major
// collections. In a build without `ECO_HEAP_VALIDATE` the last two tests can pass although a slot was missed, as their
// comments explain.

#include "WideKindsTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <cstring>
#include <sstream>
#include <string>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

#if !defined(_WIN32)
/// Runs `f` in a forked child process and waits for it. Returns the child's exit code, which is 0 if `f` returns, or
/// the negated signal number if a signal ended the child.
///
/// `f` must not throw, because the exception would carry the child on into the caller. A failed `fork` is not
/// detected.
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

/// Returns a slot that holds the heap word `p`.
Unboxable boxed(HPointer p) {
    Unboxable u;
    u.p = p;
    return u;
}

/// Returns a slot that holds `v` as a raw Int.
Unboxable rawInt(i64 v) {
    Unboxable u;
    u.i = v;
    return u;
}

/// Returns the word of `p` in the type that the C functions of the runtime take.
HPtr toHPtr(HPointer p) {
    HPtr h;
    std::memcpy(&h.bits, &p, sizeof(h.bits));
    return h;
}

/// Returns what `eco_print_value`, the runtime's untyped printer, prints for `v`.
std::string printed(HPtr v) {
    std::ostringstream out;
    void* prev = eco_set_output_stream(&out);
    eco_print_value(v);
    eco_set_output_stream(prev);
    return out.str();
}

/// Returns `s` between double quotes, as the printer writes a String that needs no escapes.
std::string quoted(const std::string& s) { return "\"" + s + "\""; }

/// Returns the value of the boxed Int that `slot` refers to.
[[maybe_unused]] i64 boxedIntValue(const Unboxable& slot) {
    return static_cast<ElmInt*>(Allocator::instance().resolve(slot.p))->value;
}

/// Allocates 100,000 boxed Ints of 16 bytes and keeps none. That is 1.6 MB, many times what the nursery of
/// `pressureHeapConfig` holds and a small part of the default one.
void churn() {
    for (int i = 0; i < 100000; ++i) (void)alloc::allocInt(i);
}

#if ENABLE_GC_STATS
/// Returns the number of minor collections counted so far.
[[maybe_unused]] uint64_t minorCount() { return Allocator::instance().getCombinedStats().minor_gc_count; }
#endif

/// Fills `buf` with zeroes, enough for a `T` with `slots` words after its fixed part, and returns its start as a `T`.
/// For a closure `slots` must include the extension kind words. The caller must set the header. The pointer is valid
/// until `buf` is next resized or destroyed.
template <class T> T* inBuffer(std::vector<u64>& buf, u32 slots) {
    buf.assign((sizeof(T) + slots * sizeof(Unboxable)) / sizeof(u64) + 1, 0);
    return reinterpret_cast<T*>(buf.data());
}

/// Checks `extWords` on each side of the points where a `Custom` first needs one and then two extension kind words, and
/// for the largest `Custom`, `Record` and closure.
void test_ext_words_boundaries() { G1SyntheticHeapScope g1Synthetic;
    static_assert(extWords(24, 24) == 0);
    TEST_ASSERT(extWords(24, 24) == 0);
    TEST_ASSERT(extWords(25, 24) == 1);
    TEST_ASSERT(extWords(56, 24) == 1);
    TEST_ASSERT(extWords(57, 24) == 2);
    TEST_ASSERT(extWords(2040, 24) == 63);
    TEST_ASSERT(extWords(2047, 32) == 63);
    TEST_ASSERT(extWords(2047, 20) == 64);
}

/// Checks the kind accessors on objects whose packed words say that every slot they cover is a raw Int. Each reads the
/// last covered slot as an Int and every slot after it as boxed.
///
/// The `Custom` and the `Record` declare no extension kind words, although their widths call for one. The closure has
/// one, which is 0.
void test_accessors_boxed_past_header() { G1SyntheticHeapScope g1Synthetic;
    constexpr u64 allInt = 0x5555555555555555ULL;
    std::vector<u64> cb, rb, kb;

    Custom* c = inBuffer<Custom>(cb, 30);
    c->header.tag = Tag_Custom;
    c->header.size = 30;
    c->unboxed = allInt & 0x0000FFFFFFFFFFFFULL;
    TEST_ASSERT(customSlotKind(c, 0) == 1);
    TEST_ASSERT(customSlotKind(c, 23) == 1);
    for (u32 i = 24; i < 30; ++i) TEST_ASSERT(customSlotKind(c, i) == 0);

    Record* r = inBuffer<Record>(rb, 40);
    r->header.tag = Tag_Record;
    r->header.size = 40;
    r->unboxed = allInt;
    TEST_ASSERT(recordSlotKind(r, 31) == 1);
    for (u32 i = 32; i < 40; ++i) TEST_ASSERT(recordSlotKind(r, i) == 0);

    // A closure's `header.size` counts its extension kind words: 40 slots and 1 word.
    Closure* k = inBuffer<Closure>(kb, 41);
    k->header.tag = Tag_Closure;
    k->header.size = 41;
    k->max_values = 40;
    k->unboxed = allInt & ((1ULL << 40) - 1);
    TEST_ASSERT(closureSlotKind(k, 19) == 1);
    for (u32 i = 20; i < 40; ++i) TEST_ASSERT(closureSlotKind(k, i) == 0);
}

/// Checks that a 40-field record with a raw Int in field 0 and Strings in the rest prints fields 0, 32 and 39 with
/// their values. Field 32 is the first whose kind is not in the packed word.
void test_debug_to_string_40_field_record_slot_32() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    auto& a = Allocator::instance();
    std::vector<HPointer> strs(40);
    for (int i = 1; i < 40; ++i) {
        strs[i] = alloc::allocStringFromUTF8("s" + std::to_string(i));
        a.getRootSet().addRoot(&strs[i]);
    }
    std::vector<Unboxable> v(40);
    v[0] = rawInt(5);
    for (int i = 1; i < 40; ++i) v[i] = boxed(strs[i]);
    HPointer rec = alloc::record(v, 1);   // Kind 1, a raw Int, for slot 0, and boxed for the rest.
    for (int i = 1; i < 40; ++i) a.getRootSet().removeRoot(&strs[i]);
    std::string out = printed(toHPtr(rec));
    TEST_ASSERT(out.find("f0 = 5") != std::string::npos);
    TEST_ASSERT(out.find("f32 = " + quoted("s32")) != std::string::npos);
    TEST_ASSERT(out.find("f39 = " + quoted("s39")) != std::string::npos);
}

/// Checks the copied kinds of a 40-parameter closure whose parameter 0 is a raw Int and whose others are boxed, then
/// the counts and masks of the root ranges that `pushRootsByKinds` pushes. Where a range starts is checked only for the
/// second range of the 70 slots.
///
/// With those kinds, 40 slots give one range whose mask has bits 1 to 39 set. With 70 boxed slots there are two
/// ranges, of 64 and 6 slots. The ranges are read back from the shadow stack. Nothing collects while they are there.
void test_closure_kinds_past_31_snapshot() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    std::vector<u64> kb;
    Closure* k = inBuffer<Closure>(kb, 41);
    k->header.tag = Tag_Closure;
    k->header.size = 41;   // 40 value slots and 1 extension kind word.
    k->max_values = 40;
    k->unboxed = 1;   // Kind 1, a raw Int, for slot 0.
    ClosureKinds ks;
    snapshotClosureKinds(k, ks);
    TEST_ASSERT(ks.max == 40 && ks.k == 1 && ks.ext[0] == 0);
    TEST_ASSERT(closureKindAt(ks, 0) == 1);
    TEST_ASSERT(closureKindAt(ks, 31) == 0);
    TEST_ASSERT(closureKindAt(ks, 32) == 0);

    uint64_t buf[70] = {0};
    size_t before = eco_gc_stack_range_point();
    pushRootsByKinds(buf, 40, [&](uint32_t i) { return closureKindAt(ks, i); });
    size_t after = eco_gc_stack_range_point();
    TEST_ASSERT(after == before + sizeof(StackRootRangeRec));
    const StackRootRangeRec* rec = reinterpret_cast<const StackRootRangeRec*>(before);
    TEST_ASSERT(rec->count == 40);
    TEST_ASSERT(rec->hpointer_mask == ((1ULL << 40) - 2));
    eco_gc_restore_stack_range_point(before);

    pushRootsByKinds(buf, 70, [&](uint32_t) { return 0u; });
    after = eco_gc_stack_range_point();
    TEST_ASSERT(after == before + 2 * sizeof(StackRootRangeRec));
    rec = reinterpret_cast<const StackRootRangeRec*>(before);
    TEST_ASSERT(rec[0].count == 64 && rec[0].hpointer_mask == ~uint64_t{0});
    TEST_ASSERT(reinterpret_cast<const uint64_t*>(rec[1].base) == buf + 64);
    TEST_ASSERT(rec[1].count == 6 && rec[1].hpointer_mask == 0x3FULL);
    eco_gc_restore_stack_range_point(before);
}

/// Returns the last of 40 boxed arguments, after allocating enough to cause minor collections in the nursery of
/// `pressureHeapConfig`. It is the evaluator of the closure below.
///
/// It does not root `args`. The caller must have done so, or the entry returned is stale.
[[maybe_unused]] void* eval40(void** args) {
    churn();
    return args[39];
}

/// Checks that `eco_closure_call_saturated` keeps its argument array rooted while the evaluator runs. A closure that
/// holds 20 of its 40 arguments is called with the other 20, and `eval40` must return the String passed last.
///
/// Only that argument is checked. With `ENABLE_GC_STATS` the test also requires that a minor collection ran during the
/// call.
void test_closure_call_saturated_roots_40_slots() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        auto& a = initAllocator(pressureHeapConfig());
        std::vector<HPointer> strs(40);
        for (int i = 0; i < 40; ++i) {
            strs[i] = alloc::allocStringFromUTF8("arg" + std::to_string(i));
            a.getRootSet().addRoot(&strs[i]);
        }
        HPointer c = alloc::allocClosureK(eval40, 40, PK_Boxed);
        a.getRootSet().addRoot(&c);
        for (int i = 0; i < 20; ++i)
            alloc::closureCapture(Allocator::instance().resolve(c), boxed(strs[i]), PK_Boxed);
        uint64_t newargs[20];
        for (int i = 0; i < 20; ++i) std::memcpy(&newargs[i], &strs[20 + i], sizeof(uint64_t));
#if ENABLE_GC_STATS
        const uint64_t minors = minorCount();
#endif
        HPtr res = eco_closure_call_saturated(toHPtr(c), newargs, 20, nullptr);
#if ENABLE_GC_STATS
        if (minorCount() == minors) _exit(4);   // Without a collection the test would show nothing.
#endif
        if (printed(res) != quoted("arg39")) _exit(3);
    });
    TEST_ASSERT(r == 0);
#endif
}

/// Checks the 70 values of a record that `alloc::record` builds when the nursery is full, so that it must collect while
/// it holds the fields. The 70 fields need two root ranges.
///
/// The boxed Ints are rooted separately, so the collection moves them whether or not `alloc::record` roots them. In a
/// build without `ECO_HEAP_VALIDATE`, a slot it missed can still pass, because `resolve` follows an old copy to the new
/// one if nothing has overwritten the old one. With the default heap settings the new record overwrites the old copies
/// of only the first Ints. The test does not check that a collection ran.
void test_record_70_boxed_roots_every_slot() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        auto& a = initAllocator();
        std::vector<HPointer> held(70);
        for (int i = 0; i < 70; ++i) {
            held[i] = alloc::allocInt(1000 + i);
            a.getRootSet().addRoot(&held[i]);
        }
        // Fill the nursery, so that `alloc::record` finds no room and must collect.
        while (a.allocateFast(16) != nullptr) {
        }
        std::vector<Unboxable> v(70);
        for (int i = 0; i < 70; ++i) v[i] = boxed(held[i]);
        HPointer h = alloc::record(v, 0);
        Record* obj = static_cast<Record*>(Allocator::instance().resolve(h));
        for (int i = 0; i < 70; ++i) {
            if (boxedIntValue(obj->values[i]) != 1000 + i) _exit(3);
        }
    });
    TEST_ASSERT(r == 0);
#endif
}

/// Checks fields 32 to 69 of a 70-field record of boxed Ints after a minor collection. The record is the only root, so
/// the collector reaches the Ints through its fields alone.
///
/// `churn` does not fill the default nursery, so the collection is the one the test asks for, and the check that one
/// was counted cannot fail. Nothing is allocated after it. By default a field the collector missed would still refer to
/// the intact old copy, so a build without `ECO_HEAP_VALIDATE` would not notice.
void test_record_slots_beyond_32_survive_minor_gc() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        auto& a = initAllocator();
        std::vector<Unboxable> v(70);
        for (int i = 0; i < 70; ++i) v[i] = boxed(alloc::allocInt(1000 + i));
        HPointer h = alloc::record(v, 0);
        a.getRootSet().addRoot(&h);
#if ENABLE_GC_STATS
        const uint64_t minors = minorCount();
#endif
        churn();
        a.minorGC();
#if ENABLE_GC_STATS
        if (minorCount() == minors) _exit(4);
#endif
        Record* obj = static_cast<Record*>(Allocator::instance().resolve(h));
        for (int i = 32; i < 70; ++i) {
            if (boxedIntValue(obj->values[i]) != 1000 + i) _exit(3);
        }
    });
    TEST_ASSERT(r == 0);
#endif
}

} // namespace

void registerWideKindsTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("wide kinds: extWords boundaries", test_ext_words_boundaries));
    suite.add(Testing::TestCase("wide kinds: accessors return boxed past the header (Phase 1)",
                                test_accessors_boxed_past_header));
    suite.add(Testing::TestCase(
        "wide kinds: Debug.toString of a 40-field record prints slot 32 as a string",
        test_debug_to_string_40_field_record_slot_32));
    suite.add(Testing::TestCase("wide kinds: closure kinds past slot 31 read boxed (snapshot)",
                                test_closure_kinds_past_31_snapshot));
    suite.add(Testing::TestCase("wide kinds: eco_closure_call_saturated roots 40 slots",
                                test_closure_call_saturated_roots_40_slots));
    suite.add(Testing::TestCase(
        "wide kinds: record() with 70 boxed fields roots every slot on the slow path",
        test_record_70_boxed_roots_every_slot));
    suite.add(Testing::TestCase(
        "wide kinds: slots 32..69 of a 70-field Record survive a later minor GC",
        test_record_slots_beyond_32_survive_minor_gc));
}
