// The collector finds the roots in compiled code's frames by walking the stack, and `StackWalkCheck` judges how such
// a walk ended and compares two walks of the same stack. If it accepted a bad end, or found two different walks
// equal, a walk that missed roots could go unnoticed. These tests check its judgements.
//
// No stack is walked and no heap is used. Where a test compares traces, they are made up, a trace being the record of
// what one walk saw. Each starts from the same sample: five record frames, which are frames with a stack-map record,
// four root slots, and an end at the floor, the stack address beyond which a walk need not go. The addresses in it are
// only numbers and are never read through.
//
// What the tests establish, C1 to C6 being the labels in their names:
//
// - C1: `firstDifference` finds no difference between two equal traces.
// - C2: a changed stack pointer in one record frame is reported with the index of that frame.
// - C3: an extra record frame, a missing slot and a changed slot are each reported, the last with its index.
// - C4: at the same `endIp`, `Floor` and `Outermost` count as the same end, and `NoInfo` differs from `Outermost`. Two
//   `NoInfo` ends agree at the same `endIp` and differ at another.
// - C5: `classifyWalkEnd` gives the expected verdict for eleven combinations of an end and its three flags, none of
//   them with the end `Forbidden`.
// - C6: `classifyWalkEnd` finds `Forbidden` fatal under all eight combinations of the flags, and two traces that both
//   ended that way are reported as different.
//
// Among what is not tested: a difference in a frame's `ip` or `fp`; which difference is reported when there are
// several; `Floor` against `Outermost` at different `endIp`s; two traces that end as `Corrupt`; the verdict on a
// `Corrupt` end of an unwinder walk; `describeTrace`; and whether the collector acts on a verdict or a difference.

#ifndef STACK_WALK_CHECK_TEST_HPP
#define STACK_WALK_CHECK_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the six `StackWalkCheck` tests to `suite`.
void registerStackWalkCheckTests(Testing::TestSuite& suite);

#endif  // STACK_WALK_CHECK_TEST_HPP
