// This program measures what the collector saves by leaving a JIT frame by its frame record instead of asking an
// unwinder. A frame record is the caller's frame pointer and the return address, saved at the frame pointer. The
// collector's fast stack walk, where it is available, uses it for a JIT frame that has a stack-map record, the
// compiler's list of where the frame's heap pointers are. The program times walks with the collector's frame walker,
// `StackUnwind`, and compares the cost of a compiled frame in a `Fast` walk with the cost of a host frame, one not in
// JIT code, and with the cost of a compiled frame in an `Unwinder` walk.
//
// The compiled frames are stand-ins: recursive calls of a C function, `ecoFpRec`, whose code is registered with
// `StackUnwind` as JIT code. They have no stack-map records, but the callback given to the walk says that they do.
// Built as below, `ecoFpRec` has a frame pointer and no unwind tables, so the only unwind data for it is an FDE, the
// record that describes how to unwind one range of code, which the support code registers with the public libunwind at
// run time. N dummy FDEs are registered before it. They stand for the unwind data of other JIT code, which a lookup
// that searches in the order of registration has to pass. The public libunwind is the ordinary one, which an `Unwinder`
// walk uses for every frame. A `Fast` walk steps host frames with a private copy, if the program has one, in which none
// of these FDEs is registered.
//
// Each measurement recurses once to the given depth and makes `reps` walks from there. Its result is the quickest walk.
// The walk ends before the frame of `main`, but besides the recursion it visits the function that walks and the one
// that started the recursion, and in the recursion of compiled frames also the host functions that it calls. A time per
// compiled frame is the time of the whole walk divided by the number of compiled frames, so it includes the cost of
// those other frames.
//
// It is for Linux on x86-64, and no CMake target builds it. To build it by hand, run
// `cmake --build build --target EcoPrivateUnwindObject` and then the three commands below, all from the repository
// root. Each of the three is wrapped over several lines here and must be entered as one line:
//
//   clang -O2 -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer -fno-asynchronous-unwind-tables
//     -fno-unwind-tables -fno-optimize-sibling-calls -c test/allocator/StackUnwindFpFrames.c -o /tmp/fpf.o
//
//   clang -O2 -fomit-frame-pointer -fasynchronous-unwind-tables -fno-optimize-sibling-calls
//     -c test/allocator/StackUnwindHostFrames.c -o /tmp/hf.o
//
//   clang++ -std=c++20 -O2 -I/opt/llvm-mlir/include -Iruntime/src/allocator -Itest/allocator
//     benchmarks/jit-frame-walk-bench.cpp test/allocator/StackUnwindFpSupport.cpp
//     runtime/src/allocator/StackUnwind.cpp /tmp/fpf.o /tmp/hf.o build/runtime/eco_private_unwind.o
//     -L/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu -lunwind -Wl,-rpath,/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu
//     -o /tmp/jit-frame-walk-bench
//
// Usage: jit-frame-walk-bench N depth cbEvery reps
//   N        The number of dummy FDEs.
//   depth    The depth of the recursion, 0 or more, which gives `depth` + 1 compiled frames, or as many host frames.
//   cbEvery  Puts a host frame between a compiled frame and the next one when the depth still to go is a multiple of
//            `cbEvery` other than 0. A `cbEvery` of 0 puts none.
//   reps     The number of walks in each measurement, at least 1.
// The arguments are not checked beyond their number.
//
// It prints one line of `name=value` pairs. Times are in microseconds.
//   fast_us_per_compiled_frame      The time of the `Fast` walk per compiled frame.
//   host_us_per_frame               The time of a `Fast` walk over the host recursion, per frame visited.
//   ratio                           The first of these divided by the second.
//   unwinder_us_per_compiled_frame  The time of the `Unwinder` walk per compiled frame.
//   public_lookups, reseeds, fp_steps
//                                   Three of the `Cursor::Counters` of the `Fast` walk over compiled frames.
//                                   `publicFailures` is not printed.
//   private                         1 if the program has the private copy of libunwind, with which a `Fast` walk
//                                   steps host frames, else 0.
//   frames, host_frames             The frames visited by the `Fast` walk over compiled frames, and by the one over the
//                                   host recursion.

#include "StackUnwind.hpp"
#include "StackUnwindCapture.hpp"
#include "StackUnwindFpSupport.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

using namespace Elm::StackUnwind;

namespace {

/// The kind of walk to measure, named as in `Cursor::Walk`.
enum class Mode { Fast, Unwinder };

/// One measurement: how to make its walks, and the result of the quickest. The recursion to walk is given to `measure`.
struct Bench {
    // How to make the walks
    Mode mode = Mode::Fast;
    int reps = 1;         ///< The number of walks. Below 1 none is made, and the results mean nothing.
    uintptr_t floor = 0;  ///< The `WalkOptions::floor` of the walks. `measure` sets it.
    StackBounds bounds;
    // The result
    double bestNs = 0;    ///< The time of the walk in nanoseconds, without the creation of its cursor.
    uint64_t frames = 0;  ///< The frames visited, host frames included.
    Cursor::Counters counters;
};

/// The measurement in progress, whose walks `ecoTestWalkHere` makes, or null outside `measure`. It points to the object
/// given to `measure`, and only during that call.
Bench* gBench = nullptr;

}  // namespace

// Makes the walks of `gBench` and writes the result there, or does nothing if it is null. How a walk ended is not
// checked. Returns `x`.
extern "C" long ecoTestWalkHere(long x) {
    if (gBench != nullptr) {
        Bench& b = *gBench;
        Context ctx{NoCapture{}};
        captureHere(ctx);
        WalkOptions o;
        o.floor = b.floor;
        o.bounds = b.bounds;
        b.bestNs = 1e300;
        for (int r = 0; r < b.reps; ++r) {
            Cursor c(ctx, b.mode == Mode::Fast ? Cursor::Walk::Fast : Cursor::Walk::Unwinder);
            uint64_t frames = 0;
            const auto t0 = std::chrono::steady_clock::now();
            walkFrames(c, o, [&](Cursor& cc) {
                ++frames;
                return EcoFpFrames::isRecord(cc.ip());
            });
            const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
            if (ns < b.bestNs) {
                b.bestNs = ns;
                b.frames = frames;
                b.counters = c.counters();
            }
        }
    }
    __asm__ volatile("" ::: "memory");
    return x;
}

// `ecoHostKernel` refers to this function, so it must exist. It is not called in this program: `ecoHostKernel` calls it
// only if its argument `x` is -1, and `measure` starts the recursion of compiled frames with an `x` of 0.
extern "C" void ecoTestThrow(void) { throw std::runtime_error("unused"); }

/// Carries out the measurement `b` and writes its floor and result into it.
///
/// The recursion makes `depth` + 1 host frames if `host` is true, and otherwise `depth` + 1 compiled frames, with host
/// frames between them as `cbEvery` says. `depth` must not be negative, and `b.bounds` must hold the calling thread's
/// stack bounds, without which a `Fast` walk ends at the first compiled frame. For compiled frames,
/// `EcoFpFrames::registerFpFrames` must have succeeded first.
__attribute__((noinline)) static void measure(Bench& b, long depth, long cbEvery, bool host) {
    // The address of a local is the floor, so this function's frame is the last one visited. This function must not be
    // inlined, because the frame of `main` has to lie above the floor.
    volatile char marker = 0;
    b.floor = reinterpret_cast<uintptr_t>(&marker);
    gBench = &b;
    if (host)
        ecoHostRec(depth);
    else
        ecoFpRec(depth, cbEvery, 0);
    gBench = nullptr;
    (void)marker;
}

/// Measures a `Fast` and an `Unwinder` walk over the compiled frames and a `Fast` walk over the host recursion, and
/// prints the line that the file comment describes. Returns 0 once the line is printed, 1 if the stand-in frames cannot
/// be registered or the stack bounds cannot be read, and 2 if the number of arguments is wrong. A result of 0 does not
/// mean that the walks were complete, which is not checked.
int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: %s N depth cbEvery reps\n", argv[0]);
        return 2;
    }
    const size_t n = std::strtoull(argv[1], nullptr, 10);
    const long depth = std::strtol(argv[2], nullptr, 10);
    const long cbEvery = std::strtol(argv[3], nullptr, 10);
    const int reps = std::atoi(argv[4]);
    if (!EcoFpFrames::registerFpFrames(n)) return 1;
    StackBounds bounds;
    if (!currentThreadStackBounds(bounds)) return 1;

    Bench fast;
    fast.reps = reps;
    fast.bounds = bounds;
    measure(fast, depth, cbEvery, false);
    Bench unw = fast;
    unw.mode = Mode::Unwinder;
    measure(unw, depth, cbEvery, false);
    Bench host = fast;
    measure(host, depth, cbEvery, true);

    const double compiled = static_cast<double>(depth + 1);
    const double fastUs = fast.bestNs / compiled / 1000.0;
    const double unwUs = unw.bestNs / compiled / 1000.0;
    const double hostUs = host.bestNs / static_cast<double>(host.frames) / 1000.0;
    std::printf("fast_us_per_compiled_frame=%.4f host_us_per_frame=%.4f ratio=%.3f unwinder_us_per_compiled_frame=%.4f "
                "public_lookups=%llu reseeds=%llu fp_steps=%llu private=%d frames=%llu host_frames=%llu\n",
                fastUs, hostUs, fastUs / hostUs, unwUs, (unsigned long long)fast.counters.publicLookups,
                (unsigned long long)fast.counters.reseeds, (unsigned long long)fast.counters.fpSteps,
                privateUnwinderLinked() ? 1 : 0, (unsigned long long)fast.frames, (unsigned long long)host.frames);
    EcoFpFrames::unregisterFpFrames();
    return 0;
}
