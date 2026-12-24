// The garbage collector finds the heap pointers in a thread's stack by visiting the stack's frames, so a walk that
// skips or misreads a frame can lose roots without any sign of it. `StackUnwind` has a fast way to leave the frames of
// JIT code, by the frame record (the saved frame pointer and return address that the frame pointer points to) instead
// of by unwind data. These tests check that way against a walk made with the unwinder alone.
//
// No JIT runs here. The frames come from C functions that are given the look of JIT code or of host code, which is
// everything else:
//
// - `ecoFpRec` recurses in a section registered as JIT code. It keeps frame records, and its only unwind data is what
//   `EcoFpFrames::registerFpFrames` gives the public libunwind, the ordinary one that also serves C++ exceptions. The
//   tests treat its frames as those that have a stack-map record, and call them record frames.
// - `ecoFpWrapper` is JIT code too, but the tests treat its frame as one without a stack-map record, which a walk must
//   leave with an unwinder.
// - `ecoHostKernel` and `ecoHostGc` are host code. They keep no frame pointer and put garbage in `rbp`.
//   `ecoHostKernel` is called from the recursion at regular depths and calls back into it: a host crossing.
//
// At the bottom of the recursion `ecoTestWalkHere` walks the stack, usually once with a Fast cursor and once with an
// Unwinder cursor from the same snapshot of the registers. Two walks are called equal here when they saw the same
// record frames, by instruction, stack and frame pointer, and ended in the same way at the same instruction pointer.
//
// What the tests check:
//
// - The two walks are equal over 201 record frames with 0, 20 and 100 host crossings. The Fast walk takes one
//   frame-record step for each record frame, sets its host unwinder anew once for each crossing and once more where it
//   leaves the recursion, and makes no separate lookup with the public libunwind. At each record frame it can read the
//   stack and frame pointers as registers, and refuses `rbx`.
// - The test binary contains the private copy of libunwind.
// - The wrapper's frame costs the Fast walk one public lookup, which succeeds, and the two walks are equal.
// - With the wrapper's unwind data removed, both walks end there as `WalkEnd::NoInfo`.
// - `frameRecordPlausible` accepts and rejects seven chosen pairs of frame and stack pointer.
// - A C++ exception thrown in host code passes through a record frame to its handler.
// - On a thread with a 64 MiB stack, a Fast walk visits 100,001 record frames. The two walks are compared on that
//   thread only over 2,001.
// - `currentThreadStackBounds` gives bounds that contain a local variable, on the calling thread and on a new one.
// - A frame in resolver code ends a collection's Fast walk as `WalkEnd::Forbidden`, and a walk outside a collection
//   passes it. A frame in stub code ends the Fast walk in both cases. `JitCode::kindAt` answers for addresses in and
//   beside the ranges, and `JitCode::contains` for two addresses inside ranges of code.
// - The private copy of libunwind does not step a record frame that the public one does step.
// - A walk floor, the stack address beyond which nothing need be walked, ends both walks just after the frame whose
//   stack pointer equals it.
// - With check mode on, `ThreadLocalHeap::checkStackWalkHere` aborts the process, in a spawned child, when the walk
//   ends below the floor for want of unwind data.
//
// Among what is not tested: frames made by the real JIT, the reading of heap pointers from the frames, a walk that
// meets a damaged frame record, an exception that passes through more than one record frame, and the speed of either
// walk.
//
// The tests exist only where `ECO_FP_WALK` is 1, which is on Linux x86-64 with a real unwinder.

#ifndef STACK_UNWIND_FP_TEST_HPP
#define STACK_UNWIND_FP_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests to `suite`. Adds none where the tests are not built, that is, unless `ECO_FP_WALK` is 1.
void registerStackUnwindFpTests(Testing::TestSuite& suite);

/// Runs a check walk that must abort the process, and returns only if it did not.
///
/// It is meant for a child process of its own, started with `ECO_GC_WALK_CHECK=1`, because it initialises the
/// allocator, turns the walk check on for `ecoTestWalkHere`, and undoes nothing. It sets the walk floor in its own
/// frame, removes the unwind data of the wrapper's stand-in frame, and has `ThreadLocalHeap::checkStackWalkHere` called
/// below that frame. The walk cannot get past the frame to reach the floor, which is what must abort the process.
///
/// Returns 3 if the check walk came back, which it also does when check mode is off. Returns 2 if the stand-in frames
/// could not be registered, or where the tests are not built.
int runStackWalkFloorDeathChild();

#endif  // STACK_UNWIND_FP_TEST_HPP
