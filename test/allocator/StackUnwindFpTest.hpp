/**
 * Tests of the frame-record stack walk (HEAP_101, plans/eco-run-jit-08-jit-frame-walk.md, cases F1-F10): a Fast
 * walk over stand-in JIT frames (frame records, unwind data only through __register_frame, StackUnwindFpFrames.c)
 * and host frames (no frame pointer, garbage in rbp, StackUnwindHostFrames.c) sees the same frames as the unwinder
 * walk, with the expected frame-record steps, re-seeds and public-unwinder lookups; frame-record plausibility; C++
 * exceptions through registered frames; deep recursion; stack bounds; stub and resolver ranges. Linux x86-64 only:
 * elsewhere nothing is registered.
 */

#ifndef STACK_UNWIND_FP_TEST_HPP
#define STACK_UNWIND_FP_TEST_HPP

#include "../TestSuite.hpp"

void registerStackUnwindFpTests(Testing::TestSuite& suite);

// The body of the isolated-child kind `walk-floor-death` (test/main.cpp, 08 review W7): with a heap, the walk floor
// set in this frame and the wrapper's FDE gone, runs ThreadLocalHeap::checkStackWalkHere from the bottom of the
// stand-in frames, which must abort ("ended early"). Returns 3 if it does not; 2 where the walk is not built.
int runStackWalkFloorDeathChild();

#endif  // STACK_UNWIND_FP_TEST_HPP
