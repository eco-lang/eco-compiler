// A closure records the kind of each of its slots: boxed (a heap word), or a raw Int, Float or Char. The kinds of
// parameters 0 to 19 are in its packed word. Those of the rest are in K = `extWords(max_values, 20)` extension kind
// words, one for every 32 parameters, which are the last words of the object. Their place depends on how many value
// slots the object has, and a closure that `eco_pap_extend_l` makes has only as many as it has arguments, so extending
// moves them. A kind lost or misplaced on the way can make the collector follow a number as a reference, or miss a
// reference. The tests that extend closures look for that on both sides of the first two arities where K changes, and
// at three larger arities.
//
// The main fixture is `runChain`. It builds a closure with no arguments whose slot kinds cycle Int, Float, Char, boxed,
// extends it a fixed number of arguments at a time with collections in between, and passes the last arguments to
// `eco_closure_call_saturated`, whose evaluator compares every argument with the value expected for its slot. Some raw
// Ints are passed for boxed slots, so that the runtime has to box them. Making a box aborts where `BoxPolicy.hpp`
// forbids primitive boxes.
//
// Tests that use the heap run in a forked child, so that a crash or an abort there fails one test and does not end the
// test program. On Windows those tests check nothing and pass.
//
// What the tests establish:
//
// - Arities 20, 21, 52, 53, 300 and 2047: each closure of the chain has the right counts, slot kinds and values, again
//   after each forced collection, and the evaluator runs once with the right arguments. This is done with 1, 7, 20 and
//   63 arguments at a time.
// - Arity 1100: the same, with a configuration that puts closures of more than 8 KiB outside the nursery.
// - `eco_alloc_closure_fn` gives a closure with the right size and stage arity and extension kind words of zero, and
//   arity 2048 ends the process with SIGABRT.
// - Capturing a raw Int at slot 20 with `alloc::closureCapture` ends the process with SIGABRT.
// - Kernel evaluator descriptors for arity 20 and 21 are distinct, and closures using them can be applied.
// - `getAllBoxedLayout` gives the parameter count it was asked for, at 64, 100 and 2047.
// - `makeEvalParamLayout` gives a layout that reads correctly as an `EvalParamLayout`.
//
// Among what is not tested: evaluators that return a raw Int, Float or Char; boxed arguments passed for raw slots; Char
// values above U+FFFF; an extend by more than 63 arguments; and where the closures of the arity 1100 test are placed.

#include "WideClosureTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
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

// The layout that compiled code relies on, the slot and arity limits, and the number of extension kind words on both
// sides of the first two arities where it changes and at the largest arity.
static_assert(sizeof(Closure) == 24, "Closure base is 24 bytes");
static_assert(offsetof(EvaluatorDesc, stage_arity) == 18, "stage_arity:u16 at +18");
static_assert(offsetof(EvaluatorDesc, result_kind) == 17, "result_kind at +17");
static_assert(offsetof(EvaluatorDesc, sat) == 24, "sat at +24");
static_assert(sizeof(EvaluatorDesc) == 24, "EvaluatorDesc header is 24 bytes");
static_assert(offsetof(EvalParamLayout, num_params) == 0, "num_params at +0");
static_assert(offsetof(EvalParamLayout, result_kind) == 2, "result_kind at +2");
static_assert(offsetof(EvalParamLayout, kinds) == 4, "kinds at +4");
static_assert(CLOSURE_HDR_SLOTS == 20 && CLOSURE_MAX_ARITY == 2047 && SAT_MAX_ARITY == 20);
static_assert(extWords(20, CLOSURE_HDR_SLOTS) == 0 && extWords(21, CLOSURE_HDR_SLOTS) == 1);
static_assert(extWords(52, CLOSURE_HDR_SLOTS) == 1 && extWords(53, CLOSURE_HDR_SLOTS) == 2);
static_assert(extWords(2047, CLOSURE_HDR_SLOTS) == 64);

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

/// Returns the slot kind the fixture gives slot `i`: Int, Float, Char and boxed in turn.
u8 kindFor(u32 i) {
    static const u8 k[4] = {PK_Int, PK_Float, PK_Char, PK_Boxed};
    return k[i % 4];
}
/// Returns the Int that slot `i` carries, raw in an Int slot and as a boxed Int in a boxed slot.
i64 intVal(u32 i) { return static_cast<i64>(i) * 7 + 1; }
/// Returns the Float that slot `i` carries if it is a Float slot.
double floatVal(u32 i) { return static_cast<double>(i) + 0.5; }
/// Returns the code point that slot `i` carries if it is a Char slot.
///
/// An odd `i` gives one above U+FFFF, but the fixture's Char slots are all even, so none of them carries one.
u32 charVal(u32 i) { return (i % 2 ? 0x1F600u : 65u) + i % 1000; }

/// Returns the slot word for the value of slot `i` as a raw value of kind `k`, a Char zero-extended to 64 bits.
/// Returns 0 for a boxed `k`, whose object the caller must allocate.
uint64_t rawFor(u32 i, u8 k) {
    switch (k) {
        case PK_Int: return static_cast<uint64_t>(intVal(i));
        case PK_Float: { double f = floatVal(i); uint64_t r; std::memcpy(&r, &f, 8); return r; }
        case PK_Char: return charVal(i);
        default: return 0;
    }
}

/// Returns the kind in which `runChain` passes the argument for slot `i`.
///
/// It is the slot's own kind, except that every other boxed slot is passed a raw Int, which the runtime must box. The
/// branch that would pass a boxed Int for an Int slot is never taken, because Int slots are multiples of 4.
u8 callerKindFor(u32 i) {
    const u8 k = kindFor(i);
    if (k == PK_Int && i % 8 == 1) return PK_Boxed;
    if (k == PK_Boxed && i % 8 == 3) return PK_Int;
    return k;
}

/// Returns the value of the boxed Int whose heap word is `bits`, or `INT64_MIN` if the object is not a boxed Int.
/// `bits` must refer to a heap object.
i64 boxedInt(uint64_t bits) {
    HPointer hp;
    std::memcpy(&hp, &bits, sizeof(hp));
    void* o = Allocator::instance().resolve(hp);
    if (!o || getHeader(o)->tag != Tag_Int) return INT64_MIN;
    return static_cast<ElmInt*>(o)->value;
}

// An evaluator receives nothing but its arguments, so `runChain` and `evalCheck` communicate through these.

/// The number of arguments `evalCheck` checks.
u32 g_expectMax = 0;
/// Whether every argument was right in the last call of `evalCheck`. `runChain` clears it before its call.
bool g_ok = false;
/// The number of calls of `evalCheck` so far.
u32 g_calls = 0;

/// Returns whether the slot word `raw` holds the value the fixture gives slot `i`, read as that slot's kind.
bool slotOk(u32 i, uint64_t raw) {
    switch (kindFor(i)) {
        case PK_Int: return static_cast<i64>(raw) == intVal(i);
        case PK_Float: { double f; std::memcpy(&f, &raw, 8); return f == floatVal(i); }
        case PK_Char: return raw == static_cast<uint64_t>(charVal(i));
        default: return boxedInt(raw) == intVal(i);
    }
}

/// Checks the first `g_expectMax` arguments, as the evaluator of the fixture's closures. It records the outcome in
/// `g_ok`, counts the call in `g_calls`, and returns a boxed Int, 1 if all were right and 0 if not.
void* evalCheck(void** args) {
    ++g_calls;
    bool ok = true;
    for (u32 i = 0; i < g_expectMax; ++i)
        ok = ok && slotOk(i, reinterpret_cast<uint64_t>(args[i]));
    g_ok = ok;
    return reinterpret_cast<void*>(eco_alloc_int(ok ? 1 : 0).toBits());
}

/// Returns the heap word of a new closure of `evalCheck` with stage arity `max` and no arguments, laid out as compiled
/// code lays one out: with the kinds of all its parameters already recorded. May collect.
///
/// `allocClosureK` records every parameter as boxed, so the kinds are written here, before anything can move the
/// object.
uint64_t makeCompiledClosure(u32 max) {
    HPointer c = alloc::allocClosureK(evalCheck, max, PK_Boxed);
    Closure* cl = static_cast<Closure*>(Allocator::instance().resolve(c));
    u64 hdr = 0;
    for (u32 i = 0; i < std::min(max, CLOSURE_HDR_SLOTS); ++i) hdr |= u64(kindFor(i)) << (2 * i);
    cl->unboxed = hdr;
    const u32 K = extWords(max, CLOSURE_HDR_SLOTS);
    u64* ext = reinterpret_cast<u64*>(&cl->values[max]);
    for (u32 j = 0; j < K; ++j) {
        u64 w = 0;
        for (u32 b = 0; b < SLOTS_PER_EXT_WORD; ++b) {
            const u32 s = CLOSURE_HDR_SLOTS + j * SLOTS_PER_EXT_WORD + b;
            if (s < max) w |= u64(kindFor(s)) << (2 * b);
        }
        ext[j] = w;
    }
    uint64_t bits;
    std::memcpy(&bits, &c, sizeof(bits));
    return bits;
}

/// Returns the closure whose heap word is `bits`. The pointer is valid until the next call that may collect.
Closure* closureOf(uint64_t bits) {
    HPointer hp;
    std::memcpy(&hp, &bits, sizeof(hp));
    return static_cast<Closure*>(Allocator::instance().resolve(hp));
}

/// Checks the closure whose heap word is `bits`, and ends the process with an exit status of 10 to 15 naming the first
/// check that fails, so it must run in a child.
///
/// The closure must hold `n` arguments of `max`, have room for either `n` or `max` values besides its extension kind
/// words, and be well formed. All `max` parameters must have the fixture's kinds, read both from the closure and from a
/// `ClosureKinds` copy, and the `n` arguments must have the fixture's values.
void checkClosure(uint64_t bits, u32 n, u32 max) {
    Closure* cl = closureOf(bits);
    if (cl->n_values != n || cl->max_values != max) _exit(10);
    if (cl->header.size != n + extWords(max, CLOSURE_HDR_SLOTS) &&
        cl->header.size != max + extWords(max, CLOSURE_HDR_SLOTS)) _exit(11);
    if (!closureWellFormed(cl)) _exit(12);
    ClosureKinds ks;
    snapshotClosureKinds(cl, ks);
    for (u32 i = 0; i < max; ++i) {
        if (closureSlotKind(cl, i) != kindFor(i)) _exit(13);
        if (closureKindAt(ks, i) != kindFor(i)) _exit(14);
    }
    for (u32 i = 0; i < n; ++i)
        if (!slotOk(i, static_cast<uint64_t>(cl->values[i].i))) _exit(15);
}

/// Extends a new closure of stage arity `max` by `step` arguments at a time, calls it with the last of them, and checks
/// every closure on the way and the call. A failure ends the process with a nonzero exit status, 20 to 23 for the
/// checks made here, so it must run in a child.
///
/// Collections are forced after some of the extends, minor and major in turn starting with a minor. There are at most
/// 14 of them, and about 8 in a long chain. When `step` is at least `max` the one call takes all the arguments, so
/// nothing is extended and no collection is forced.
[[maybe_unused]] void runChain(u32 max, u32 step) {
    uint64_t clo = makeCompiledClosure(max);
    StackRootGuard guard(reinterpret_cast<HPointer*>(&clo));
    checkClosure(clo, 0, max);
    const u32 chunks = (max + step - 1) / step;
    const u32 gcEvery = std::max<u32>(1, chunks / 8);
    u32 n = 0, chunk = 0;
    g_expectMax = max;
    g_ok = false;
    const u32 callsBefore = g_calls;
    while (n < max) {
        const u32 take = std::min(step, max - n);
        std::vector<uint64_t> args(take, 0);
        std::vector<unsigned char> lbuf(4 + take, 0);
        auto* layout = reinterpret_cast<EvalParamLayout*>(lbuf.data());
        layout->num_params = static_cast<unsigned short>(take);
        for (u32 j = 0; j < take; ++j) layout->kinds[j] = callerKindFor(n + j);
        // Rooted while still zero, because allocating a boxed argument may collect.
        const size_t saved = eco_gc_stack_range_point();
        pushRootsByKinds(args.data(), take, [&](uint32_t j) { return layout->kinds[j]; });
        for (u32 j = 0; j < take; ++j) {
            const u32 s = n + j;
            const u8 ck = layout->kinds[j];
            if (ck == PK_Boxed) args[j] = eco_alloc_int(intVal(s)).toBits();
            else if (kindFor(s) == PK_Boxed) args[j] = static_cast<uint64_t>(intVal(s));  // Raw Int for a boxed slot.
            else args[j] = rawFor(s, ck);
        }
        if (n + take == max) {
            HPtr r = eco_closure_call_saturated(HPtr::fromBits(clo), args.data(), take, layout);
            eco_gc_restore_stack_range_point(saved);
            if (g_calls != callsBefore + 1) _exit(20);
            if (!g_ok) _exit(21);
            if (boxedInt(r.toBits()) != 1) _exit(22);
        } else {
            HPtr e = eco_pap_extend_l(HPtr::fromBits(clo), args.data(), take, layout);
            eco_gc_restore_stack_range_point(saved);
            clo = e.toBits();
            if (clo == 0) _exit(23);
            checkClosure(clo, n + take, max);
            if (++chunk % gcEvery == 0) {
                if ((chunk / gcEvery) % 2) Allocator::instance().minorGC();
                else Allocator::instance().majorGC();
                checkClosure(clo, n + take, max);
            }
        }
        n += take;
    }
}

/// Runs `runChain` for stage arity `max` with 1, 7, 20 and 63 arguments at a time, all in one child, and fails the test
/// unless the child exits with 0. Does nothing on Windows.
///
/// The child's heap is configured by `*cfg`, or by `pressureHeapConfig()` if `cfg` is null.
void runArity(u32 max, const HeapConfig* cfg) {
#if defined(_WIN32)
    (void)max;
    (void)cfg;
#else
    int r = runInChild([&] {
        if (cfg) initAllocator(*cfg);
        else initAllocator(pressureHeapConfig());
        for (u32 step : {1u, 7u, 20u, 63u}) runChain(max, step);
    });
    TEST_ASSERT(r == 0);
#endif
}

/// Runs the chains at the largest arity that needs no extension kind word. With 20 and 63 arguments at a time the
/// closure is called at once, without an extend.
void test_wide_closure_20() { G1SyntheticHeapScope g1Synthetic; runArity(20, nullptr); }
/// Runs the chains at the smallest arity that needs an extension kind word.
void test_wide_closure_21() { G1SyntheticHeapScope g1Synthetic; runArity(21, nullptr); }
/// Runs the chains at the largest arity that needs only one extension kind word.
void test_wide_closure_52() { G1SyntheticHeapScope g1Synthetic; runArity(52, nullptr); }
/// Runs the chains at the smallest arity that needs two extension kind words.
void test_wide_closure_53() { G1SyntheticHeapScope g1Synthetic; runArity(53, nullptr); }
/// Runs the chains at an arity with nine extension kind words, the last of them partly used.
void test_wide_closure_300() { G1SyntheticHeapScope g1Synthetic; runArity(300, nullptr); }
/// Runs the chains at the largest arity a closure can have, with 64 extension kind words.
void test_wide_closure_2047() { G1SyntheticHeapScope g1Synthetic; runArity(2047, nullptr); }

/// Runs the chains at arity 1100 with `large_ptr_nursery_divisor` 0, so that closures above the 8 KiB threshold set
/// here go to the YLOS, the space for young large objects outside the nursery.
///
/// Those are the first closure and the extended ones with more than 987 arguments. The one with 987 is exactly 8 KiB,
/// and `eco_pap_extend_l` tries the nursery first for it, as for the smaller ones. No assertion checks where any of
/// them is.
void test_wide_closure_1100_ylos() { G1SyntheticHeapScope g1Synthetic;
    HeapConfig cfg;
    cfg.alloc_buffer_size = 32 * 1024;
    cfg.nursery_block_count = 4;
    cfg.nursery_max_block_count = 4;
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size = 512ULL * 1024 * 1024;
    cfg.large_object_threshold = 8 * 1024;
    cfg.large_ptr_nursery_divisor = 0;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode = 0;
    cfg.validate();
    runArity(1100, &cfg);
}

/// Checks closures from `eco_alloc_closure_fn` at arities from 0 to 2047: the header size, that they are well formed,
/// that every extension kind word is 0, and the descriptor's stage arity. Then checks that arity 2048 ends a second
/// child with SIGABRT; the message is not checked.
///
/// Allocation does not promise zeroed memory, so the runtime has to write these words. The test does not dirty the
/// memory first, so it can miss a word left unwritten where the memory was already zero. `alloc::allocClosureK` has
/// code of its own for this, which is not checked here.
void test_alloc_writes_zero_ext_words() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        initAllocator();
        for (u32 max : {0u, 19u, 20u, 21u, 52u, 53u, 2047u}) {
            HPtr c = eco_alloc_closure_fn(reinterpret_cast<void*>(&evalCheck), max, 0);
            Closure* cl = closureOf(c.toBits());
            const u32 K = extWords(max, CLOSURE_HDR_SLOTS);
            if (cl->header.size != max + K) _exit(2);
            if (!closureWellFormed(cl)) _exit(3);
            const u64* ext = closureExtWords(cl);
            for (u32 j = 0; j < K; ++j) if (ext[j] != 0) _exit(4);
            if (cl->evaluator->stage_arity != max) _exit(5);
        }
        int rr = runInChild([] { (void)eco_alloc_closure_fn(reinterpret_cast<void*>(&evalCheck), 2048, 0); });
        if (rr != -SIGABRT) _exit(6);
    });
    TEST_ASSERT(r == 0);
#endif
}

/// Checks that `alloc::closureCapture` of a raw Int at slot 20, after 20 boxed captures, ends the child with SIGABRT.
///
/// `closureCapture` records kinds only in the packed word, so past slot 19 a raw value would read as boxed. The message
/// is not checked, so an abort in an earlier step would pass too.
void test_closure_capture_typed_at_20_aborts() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        initAllocator();
        HPointer c = alloc::allocClosureK(evalCheck, 30, PK_Boxed);
        for (int i = 0; i < 20; ++i) {
            Unboxable u;
            u.p = alloc::allocInt(i);
            alloc::closureCapture(Allocator::instance().resolve(c), u, PK_Boxed);
        }
        Unboxable v;
        v.i = 7;
        alloc::closureCapture(Allocator::instance().resolve(c), v, PK_Int);
    });
    TEST_ASSERT(r == -SIGABRT);
#endif
}

/// The number of arguments `evalSumBoxed` adds up.
u32 g_sumArity = 0;
/// The sum `evalSumBoxed` last computed.
i64 g_sum = 0;
/// Adds up its first `g_sumArity` arguments, which must be boxed Ints, as an evaluator. It stores the sum in `g_sum`
/// and returns it as a boxed Int.
[[maybe_unused]] void* evalSumBoxed(void** args) {
    i64 s = 0;
    for (u32 i = 0; i < g_sumArity; ++i) s += boxedInt(reinterpret_cast<uint64_t>(args[i]));
    g_sum = s;
    return reinterpret_cast<void*>(eco_alloc_int(s).toBits());
}

/// Checks the interned descriptors of one evaluator at arity 20, the largest with a `sat` table, and at 21. They are
/// distinct and have the right stage arity, closures from `alloc::allocClosureK` use them, and applying each closure to
/// all its arguments at once with `eco_apply_closure` gives the right sum.
///
/// The last `sat` entry at arity 20 must be null. That the descriptor at 21 has no `sat` table is not checked.
void test_kernel_desc_above_sat_max() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    int r = runInChild([] {
        initAllocator();
        const EvaluatorDesc* d20 = ecoDescForKernelEvaluator(evalSumBoxed, 20, 0);
        const EvaluatorDesc* d21 = ecoDescForKernelEvaluator(evalSumBoxed, 21, 0);
        if (d20 == d21) _exit(2);
        if (d20->stage_arity != 20 || d21->stage_arity != 21) _exit(3);
        if (d20->sat[20] != nullptr) _exit(4);
        for (u32 arity : {20u, 21u}) {
            g_sumArity = arity;
            HPointer c = alloc::allocClosureK(evalSumBoxed, arity, PK_Boxed);
            Closure* cl = static_cast<Closure*>(Allocator::instance().resolve(c));
            if (cl->evaluator != (arity == 20 ? d20 : d21)) _exit(5);
            std::vector<uint64_t> args(arity, 0);
            const size_t saved = eco_gc_stack_range_point();
            pushRootsByKinds(args.data(), arity, [](uint32_t) { return 0u; });
            StackRootGuard g(&c);
            i64 expect = 0;
            for (u32 i = 0; i < arity; ++i) {
                args[i] = eco_alloc_int(intVal(i)).toBits();
                expect += intVal(i);
            }
            uint64_t cbits;
            std::memcpy(&cbits, &c, sizeof(cbits));
            HPtr res = eco_apply_closure(HPtr::fromBits(cbits), args.data(), arity);
            eco_gc_restore_stack_range_point(saved);
            if (boxedInt(res.toBits()) != expect || g_sum != expect) _exit(6);
        }
    });
    TEST_ASSERT(r == 0);
#endif
}

/// Checks the layouts of `getAllBoxedLayout`, guarding against a parameter count cut down to a smaller limit.
///
/// At 100 parameters, for each result kind, it checks the count, the result kind, that every parameter is boxed, and
/// that a second call returns the same pointer. At 64 it checks the count and the result kind, and at 2047 only the
/// count.
void test_all_boxed_layout_100() { G1SyntheticHeapScope g1Synthetic;
    for (uint8_t K = 0; K < 4; ++K) {
        const EvalParamLayout* l = getAllBoxedLayout(100, K);
        TEST_ASSERT(l != nullptr);
        TEST_ASSERT(l->num_params == 100);
        TEST_ASSERT(l->result_kind == K);
        for (u32 i = 0; i < 100; ++i) TEST_ASSERT(l->kinds[i] == 0);
        TEST_ASSERT(getAllBoxedLayout(100, K) == l);
    }
    const EvalParamLayout* l64 = getAllBoxedLayout(64, 2);
    TEST_ASSERT(l64->num_params == 64 && l64->result_kind == 2);
    const EvalParamLayout* l2047 = getAllBoxedLayout(CLOSURE_MAX_ARITY, 0);
    TEST_ASSERT(l2047->num_params == CLOSURE_MAX_ARITY);
}

/// Checks that the count, result kind and parameter kinds given to `makeEvalParamLayout` are read back through the
/// `EvalParamLayout` that `asLayout` returns.
void test_make_eval_param_layout() { G1SyntheticHeapScope g1Synthetic;
    static constexpr auto l = makeEvalParamLayout<3>(2, {1, 0, 3});
    const EvalParamLayout* p = asLayout(&l);
    TEST_ASSERT(p->num_params == 3);
    TEST_ASSERT(p->result_kind == 2);
    TEST_ASSERT(p->kinds[0] == 1 && p->kinds[1] == 0 && p->kinds[2] == 3);
}

} // namespace

void registerWideClosureTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("WideClosure: arity 20 extend chains + GC + saturate", test_wide_closure_20));
    suite.add(Testing::TestCase("WideClosure: arity 21 extend chains + GC + saturate", test_wide_closure_21));
    suite.add(Testing::TestCase("WideClosure: arity 52 extend chains + GC + saturate", test_wide_closure_52));
    suite.add(Testing::TestCase("WideClosure: arity 53 extend chains + GC + saturate", test_wide_closure_53));
    suite.add(Testing::TestCase("WideClosure: arity 300 extend chains + GC + saturate", test_wide_closure_300));
    suite.add(Testing::TestCase("WideClosure: arity 1100 in the YLOS (divisor 0)", test_wide_closure_1100_ylos));
    suite.add(Testing::TestCase("WideClosure: arity 2047 extend chains + GC + saturate", test_wide_closure_2047));
    suite.add(Testing::TestCase("WideClosure: allocation writes zero ext words; 2048 aborts",
                                test_alloc_writes_zero_ext_words));
    suite.add(Testing::TestCase("WideClosure: closureCapture of a typed kind at idx 20 aborts",
                                test_closure_capture_typed_at_20_aborts));
    suite.add(Testing::TestCase("WideClosure: kernel descriptor above SAT_MAX_ARITY has no sat slots",
                                test_kernel_desc_above_sat_max));
    suite.add(Testing::TestCase("WideClosure: getAllBoxedLayout(100, K) has num_params 100",
                                test_all_boxed_layout_100));
    suite.add(Testing::TestCase("WideClosure: makeEvalParamLayout matches EvalParamLayout",
                                test_make_eval_param_layout));
}
