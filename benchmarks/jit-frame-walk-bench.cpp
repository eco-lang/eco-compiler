// Measures the GC stack walk's frame-record (Fast) mode over stand-in JIT frames (HEAP_101,
// plans/eco-run-jit-08-jit-frame-walk.md step 9, acceptance A1): the time per compiled frame of a Fast walk
// against the time per host frame, with N FDEs registered with the public libunwind before the frames' own (so a
// public lookup would scan them all), and against the unwinder walk. Hand-built, from the repository root, after
// `cmake --build build --target EcoPrivateUnwindObject`:
//
//   clang -O2 -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer -fno-asynchronous-unwind-tables \
//     -fno-unwind-tables -fno-optimize-sibling-calls -c test/allocator/StackUnwindFpFrames.c -o /tmp/fpf.o
//   clang -O2 -fomit-frame-pointer -fasynchronous-unwind-tables -fno-optimize-sibling-calls \
//     -c test/allocator/StackUnwindHostFrames.c -o /tmp/hf.o
//   clang++ -std=c++20 -O2 -I/opt/llvm-mlir/include -Iruntime/src/allocator -Itest/allocator \
//     benchmarks/jit-frame-walk-bench.cpp test/allocator/StackUnwindFpSupport.cpp \
//     runtime/src/allocator/StackUnwind.cpp /tmp/fpf.o /tmp/hf.o build/runtime/eco_private_unwind.o \
//     -L/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu -lunwind -Wl,-rpath,/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu \
//     -o /tmp/jit-frame-walk-bench
//
// Usage: jit-frame-walk-bench N depth cbEvery reps
//   N        dummy FDEs registered before the frames' own
//   depth    recursion depth of the stand-in JIT frames (depth + 1 compiled frames) and of the host recursion
//   cbEvery  a host frame between compiled frames every cbEvery levels (0: none)
//   reps     walks per measurement; the best is kept
// Prints: fast_us_per_compiled_frame=<x> host_us_per_frame=<h> ratio=<x/h> unwinder_us_per_compiled_frame=<u>
//         public_lookups=<n> reseeds=<r> fp_steps=<s>
// Every walk stops at a floor just below main's frame, so only the measured frames count.

#include "StackUnwind.hpp"
#include "StackUnwindCapture.hpp"
#include "StackUnwindFpSupport.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

using namespace Elm::StackUnwind;

namespace {

enum class Mode { Fast, Unwinder };

struct Bench {
    Mode mode = Mode::Fast;
    int reps = 1;
    uintptr_t floor = 0;
    StackBounds bounds;
    double bestNs = 0;
    uint64_t frames = 0;
    Cursor::Counters counters;
};

Bench* gBench = nullptr;

}  // namespace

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

extern "C" void ecoTestThrow(void) { throw std::runtime_error("unused"); }

__attribute__((noinline)) static void measure(Bench& b, long depth, long cbEvery, bool host) {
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
