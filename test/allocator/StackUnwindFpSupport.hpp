// In its fast mode the collector's stack walker, `StackUnwind`, can leave a frame of just-in-time compiled (JIT) code
// in another way than a host frame, a frame of any other code. This support code lets a program exercise that without a
// JIT: it makes plain compiled C functions look like JIT code to the walker.
//
// Two things mark code as JIT code here. Its address range is registered with `StackUnwind::JitCode`, and its unwind
// data is given to the unwinder at run time, by `__register_frame`, instead of lying in the executable. That data is a
// set of FDEs, DWARF records that each say how to unwind one range of code. As the JIT does, this code registers them
// one at a time. Only the public libunwind, the one that defines `__register_frame`, learns of them. The private copy
// that a fast walk can use for host frames, if the program has one, does not.
//
// The stand-in functions are written in C, and call each other to build a stack of mixed frames:
//
// - `ecoFpRec` and `ecoFpWrapper` (StackUnwindFpFrames.c) stand for JIT code. Each is alone in a linker section of its
//   own, is built with a frame pointer, and must be built without unwind tables, so that the FDE registered here is the
//   only unwind data for it. `ecoFpRec` stands for JIT code with a stack-map record, the compiler's list of where a
//   frame's heap pointers are, and `ecoFpWrapper` for JIT code without one. Neither really has a record: a walk's
//   callback makes the difference, by asking `isRecord`.
// - `ecoHostKernel`, `ecoHostGc` and `ecoHostRec` (StackUnwindHostFrames.c) stand for host code. They are built
//   without a frame pointer, and the first two put garbage in `rbp` before they call on, so a walk that followed `rbp`
//   through them would go wrong.
//
// A program that uses this must define `ecoTestWalkHere` and `ecoTestThrow`, which the host functions call.
//
// It is for x86-64, and for a linker that defines `__start_` and `__stop_` symbols for a section.

#ifndef ECO_STACK_UNWIND_FP_SUPPORT_H
#define ECO_STACK_UNWIND_FP_SUPPORT_H

#include <cstddef>
#include <cstdint>

// Each of the first five functions returns one more than the function it calls returned. A `depth` must not be
// negative.
extern "C" {
/// Makes `depth` + 1 frames of its own, the innermost of which calls `ecoHostGc(x)`.
///
/// A frame whose own `depth` is not 0 and is a multiple of `cbEvery` makes the next one through `ecoHostKernel`, which
/// puts a host frame between the two. This includes the outermost frame. A `cbEvery` of 0 puts none. With an `x` of -1,
/// the first `ecoHostKernel` reached calls `ecoTestThrow`.
long ecoFpRec(long depth, long cbEvery, long x);

/// Calls `ecoFpRec` with the same arguments, from one JIT frame without a record.
long ecoFpWrapper(long depth, long cbEvery, long x);

/// Calls `ecoFpRec` with the same arguments, or, if `x` is -1, calls `ecoTestThrow` first.
long ecoHostKernel(long depth, long cbEvery, long x);

/// Calls `ecoTestWalkHere(x)`. It stands for the runtime call in which a collection happens.
long ecoHostGc(long x);

/// Makes `depth` + 1 host frames of its own, the innermost of which calls `ecoTestWalkHere(-2)`.
long ecoHostRec(long depth);

/// Is called with the stand-in frames on the stack, so that it can walk them. The program that uses this code defines
/// it. `ecoHostGc` passes on its own argument, and `ecoHostRec` passes -2.
long ecoTestWalkHere(long x);

/// Is called by `ecoHostKernel` when its `x` is -1, to throw a C++ exception through the stand-in frames. The program
/// that uses this code defines it. If it returns, the recursion goes on.
void ecoTestThrow(void);
}

namespace EcoFpFrames {

/// Returns the address of the first byte of the section that holds `ecoFpRec`.
uintptr_t framesLo();

/// Returns the address just after the section that holds `ecoFpRec`.
uintptr_t framesHi();

/// Returns the address of the first byte of the section that holds `ecoFpWrapper`.
uintptr_t wrapLo();

/// Returns the address just after the section that holds `ecoFpWrapper`.
uintptr_t wrapHi();

/// Makes the sections of `ecoFpRec` and `ecoFpWrapper` look like JIT code, until `unregisterFpFrames`, and returns
/// whether it did.
///
/// It gives the unwinder an FDE for each section and adds each section to `StackUnwind::JitCode` as `Kind::Code`.
/// Before those two FDEs it registers `dummyFdes` others, which describe no code that runs. They stand for the unwind
/// data of other JIT code: a lookup that searches in the order of registration has to pass them all.
///
/// Returns false, and changes nothing, if the sections are registered already, or if one of them does not start with
/// `push %rbp; mov %rsp, %rbp`, the only prologue that the FDEs describe. Only the second case prints a message, on
/// stderr.
///
/// The registration is kept in globals without a lock. This function and the two below must not overlap each other, or
/// a stack walk, on another thread. `dummyFdes` is not checked: with `SIZE_MAX` the function writes outside its memory.
bool registerFpFrames(size_t dummyFdes);

/// Takes the FDE of the `ecoFpWrapper` section away from the unwinder, which leaves that function's frame without
/// unwind data. The section stays registered as JIT code. Does nothing if the FDE is not registered.
void unregisterWrapperFde();

/// Undoes `registerFpFrames`, whether or not `unregisterWrapperFde` was called since. Does nothing if nothing is
/// registered. No stand-in JIT frame may be on any stack. Must not be called after `registerFpFrames` has thrown.
void unregisterFpFrames();

/// Returns whether `ip` lies in the section of `ecoFpRec`, whose frames count as having a stack-map record.
inline bool isRecord(uintptr_t ip) { return ip >= framesLo() && ip < framesHi(); }

}  // namespace EcoFpFrames

#endif  // ECO_STACK_UNWIND_FP_SUPPORT_H
