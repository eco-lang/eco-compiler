// The garbage collector finds the heap pointers in a thread's stack by walking the stack's frames from a snapshot of
// the registers, a `StackUnwind::Context`. A snapshot describes a frame, and is good only while that frame is live.
// Once the function that took it returns, later calls reuse its stack memory, and a walk may read another call's
// return address where the function's own was. The collector would then look up the wrong call site, and with it the
// wrong stack slots, and nothing need fail at that point. `captureHere` is inlined into its caller so that the
// snapshot is of a frame that is still running. These tests check both sides of that rule.
//
// The frames are those of small functions in the source file, kept out of line, some of which record the address they
// return to. A walk is judged by comparing its instruction pointers with those addresses. No Elm heap is used and no
// JIT code is made. Walks use the default cursor, which steps with the platform's unwinder.
//
// What the tests check:
//
// - A walk from a snapshot taken in a helper that has returned does not have the helper's return address as its
//   second instruction pointer. This is the hazard itself: the test fails if such a walk gets that address right.
// - A function takes a snapshot with `captureHere` and calls another, which overwrites stack below its own frame and
//   then walks. The walk has at least four frames. The second instruction pointer is the capturing function's return
//   address, and the third is its caller's.
//
// Among what is not tested: the first instruction pointer, what the frames after the third are, the stack pointer and
// other registers at each frame, Fast cursors, `walkFrames`, and walks through JIT code. On Windows there are no tests
// here.

#ifndef STACK_UNWIND_TEST_HPP
#define STACK_UNWIND_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the two tests to `suite`, which keeps its own copies of them. On Windows it adds nothing.
void registerStackUnwindTests(Testing::TestSuite& suite);

#endif // STACK_UNWIND_TEST_HPP
