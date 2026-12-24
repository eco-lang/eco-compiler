//===- BenchmarkExports.cpp - elm-explorations/benchmark's kernel ----------===//
//
// elm-explorations/benchmark measures the speed of Elm functions by timing many calls of each. This file does the
// timing for native code, as the module `Elm.Kernel.Benchmark`. `ExplorationsKernelExports.h` states what its two
// functions do.
//
// What is measured is an `Operation`, which is the function `() -> a` itself. The package declares the type as a dummy
// with one constructor, which does not describe its values, so the compiler is told to treat the type as opaque.
//
// The time reported is that of the whole loop of calls. It includes the cost of calling a closure from C++ and any
// garbage collection that runs meanwhile. An Int, Float or Char that the function returns is discarded raw, so
// the loop makes no heap object to hold it. The loop runs on the eco thread, the one that runs Elm code, and no other
// Elm process is stepped until it ends.
//
// Nothing is caught. Benchmark.js catches what the function throws and fails the Task, with `StackOverflow` for a
// `RangeError` and `UnknownError` for anything else. Here a crash in the function, such as `Debug.todo` or a stack
// overflow, ends the process, so the Task never fails with either error. The JVM kernel does not catch a crash either.
//
// Apart from how a crash is handled, the behaviour is modelled on Benchmark.js (BSD-3-Clause, elm-explorations); the
// code is new. The JVM twin is elm-explorations-kernel/jvm/src/eco/kernel/explorations/benchmark/Benchmark.java.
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

/// Runs one sample, as the body of the Task that `sample` makes: calls the function in `captured` with `()` the number
/// of times given there, and returns a Task that succeeds with the elapsed milliseconds, a raw Float.
///
/// `captured` is the pair `(n, op)`, with `n` a raw Int. A count of 0 or less makes no call. May collect.
HPointer sampleBody(HPointer captured) {
    // `captured` is not rooted, so the pair is read in full before anything can allocate.
    auto* pair = static_cast<Tuple2*>(Allocator::instance().resolve(captured));
    const int64_t n = (tupleFieldKind(pair->header.unboxed, 0) == 1) ? pair->a.i : 0;
    HPointer closure = pair->b.p;

    // Each call may collect and move the closure; the guard keeps `closure` current for the next one. `unit` needs no
    // root, because `()` is an embedded constant.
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
    // No guard is needed here: `tuple2` roots `op` while it allocates, and `makeBinding` roots `payload`.
    Unboxable count = alloc::unboxedInt(n);
    Unboxable op;
    op.p = Export::decode(operation.toBits());
    HPointer payload = alloc::tuple2(count, op, /*unboxed_mask=*/0b01);
    return HPtr::fromBits(Export::encode(Platform::makeBinding<sampleBody>(payload)));
}

} // extern "C"
