//===- BenchmarkExports.cpp - elm-explorations/benchmark's kernel ----------===//
//
// The C exports of `Elm.Kernel.Benchmark`, the two kernels behind elm-explorations/benchmark 1.0.2's
// `Benchmark.LowLevel.operation` and `sample` (plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md).
//
// - `operation thunk` returns `thunk` (B1): an `Operation` is the `() -> a` closure itself, as in
//   Benchmark.js. `Operation` is declared `type Operation = Operation`, a dummy, so the compiler keeps it
//   kernel-owned and opaque (Visibility.elm).
// - `sample n op` returns a Binding Task (B2, KERNEL_TASK_IO_001): nothing runs when it is called. Each
//   time the scheduler steps the Task, `sampleBody` reads `std::chrono::steady_clock`, applies `op` to
//   `()` n times (none when n <= 0, as the JS `for` loop), reads the clock again and succeeds with the
//   elapsed time in milliseconds as an unboxed Float (`taskSucceedKind(unboxedFloat, 2)`, as
//   `Elm_Kernel_Scheduler_succeed_Float` does; primitive boxes are forbidden, REP_BOX_002). Each
//   application's result is discarded in the closure's own result kind (`callClosureK`), so an `op`
//   returning an Int or a Float boxes nothing.
// - Nothing is caught (B3). Benchmark.js turns a thrown `RangeError` into `StackOverflow` and any other
//   exception into `UnknownError message`. Natively a crash in the thunk (`Debug.todo`, a failed `case`)
//   ends the process with the crash's own message; on the JVM it halts the same way (the JVM's
//   `ElmCrash` is thrown only inside `Test.runThunk`, ruling M1, and a Task body never runs there). eco
//   never builds `StackOverflow` or `UnknownError` (design_docs/elm-divergence.md,
//   test/eco-divergence BenchmarkCrashInThunkTest).
//
// The payload of the Task is the pair `(n, op)`, `n` in an unboxed Int slot (kind mask 0b01).
//
// The behaviour is that of Benchmark.js (BSD-3-Clause, elm-explorations); the code is new. The JVM twin
// is elm-explorations-kernel/jvm/src/eco/kernel/explorations/benchmark/Benchmark.java.
//
//===----------------------------------------------------------------------===//

#include "ExplorationsKernelExports.h"
#include "ExportHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RuntimeExports.h"
#include "platform/ClosureCall.hpp"
#include "platform/Scheduler.hpp"
#include "platform/TaskBinding.hpp"

#include <chrono>
#include <cstdint>

using namespace Elm;
using namespace Elm::Kernel;

namespace {

// The binding body of `sample`: applies the captured closure to `()` n times between two clock reads and
// returns a Task succeeding with the elapsed milliseconds as an unboxed Float. A GC point (every
// application may allocate).
HPointer sampleBody(HPointer captured) {
    // Unpack before the first allocation: `captured` is an unrooted copy (TaskBinding.hpp).
    auto* pair = static_cast<Tuple2*>(Allocator::instance().resolve(captured));
    const int64_t n = (tupleFieldKind(pair->header.unboxed, 0) == 1) ? pair->a.i : 0;
    HPointer closure = pair->b.p;

    // B4: the closure is rooted across the loop, since each application may allocate and move it; every
    // call reads the rooted, current pointer. Nothing else is held.
    StackRootGuard guard(&closure);
    const Platform::KSlot unit = Platform::boxedSlot(alloc::unit());

    const auto t0 = std::chrono::steady_clock::now();
    for (int64_t i = 0; i < n; ++i) {
        (void)Platform::callClosureK(closure, &unit, 1);
    }
    const auto t1 = std::chrono::steady_clock::now();

    const double ms =
        static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()) / 1e6;
    return Platform::Scheduler::instance().taskSucceedKind(alloc::unboxedFloat(ms), 2);
}

} // anonymous namespace

extern "C" {

HPtr Elm_Kernel_Benchmark_operation(HPtr thunk) {
    return thunk;
}

HPtr Elm_Kernel_Benchmark_sample(int64_t n, HPtr operation) {
    // `(n, op)` with `n` raw (kind 1) and `op` boxed; `tuple2` roots the boxed field across its allocation,
    // and `makeBinding` roots the payload across its own.
    Unboxable count = alloc::unboxedInt(n);
    Unboxable op;
    op.p = Export::decode(operation.toBits());
    HPointer payload = alloc::tuple2(count, op, /*unboxed_mask=*/0b01);
    return HPtr::fromBits(Export::encode(Platform::makeBinding<sampleBody>(payload)));
}

} // extern "C"
