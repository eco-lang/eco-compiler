// Support for the frame-record walk's tests and benchmark (HEAP_101, plans/eco-run-jit-08-jit-frame-walk.md):
// registers unwind data for the stand-in JIT frames of StackUnwindFpFrames.c as the JIT registers its units', one
// __register_frame per FDE, behind `dummyFdes` empty FDEs (so the public libunwind's linear search has that many to
// pass), and registers both sections with JitCode as JIT code.

#ifndef ECO_STACK_UNWIND_FP_SUPPORT_H
#define ECO_STACK_UNWIND_FP_SUPPORT_H

#include <cstddef>
#include <cstdint>

extern "C" {
long ecoFpRec(long depth, long cbEvery, long x);
long ecoFpWrapper(long depth, long cbEvery, long x);
long ecoHostKernel(long depth, long cbEvery, long x);
long ecoHostGc(long x);
long ecoHostRec(long depth);
// Defined by the test or the benchmark: called by ecoHostGc and at the bottom of ecoHostRec.
long ecoTestWalkHere(long x);
// Defined by the test: throws a C++ exception.
void ecoTestThrow(void);
}

namespace EcoFpFrames {

// [lo, hi) of the `ecoFpRec` section and of the `ecoFpWrapper` section.
uintptr_t framesLo();
uintptr_t framesHi();
uintptr_t wrapLo();
uintptr_t wrapHi();

// Registers `dummyFdes` empty FDEs, then the FDEs of both sections, with `__register_frame`, and both sections with
// `JitCode` as Code. Checks that each section starts with `push %rbp; mov %rsp, %rbp` and returns false (with a
// message on stderr) if not. Not nestable.
bool registerFpFrames(size_t dummyFdes);

// Deregisters the wrapper section's FDE only (its JitCode range stays): its frame then has no unwind data at all.
void unregisterWrapperFde();

// Undoes `registerFpFrames`.
void unregisterFpFrames();

// Whether `ip` is a "frame with a record": inside the `ecoFpRec` section.
inline bool isRecord(uintptr_t ip) { return ip >= framesLo() && ip < framesHi(); }

}  // namespace EcoFpFrames

#endif  // ECO_STACK_UNWIND_FP_SUPPORT_H
