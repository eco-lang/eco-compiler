/**
 * Tests of the GC stack walk's differential mode (runtime/src/allocator/StackWalkCheck.hpp, HEAP_101, cases C1-C6):
 * `firstDifference` names the first difference between two walks' traces, and `classifyWalkEnd` says which ends of
 * a walk are fatal. Pure: no stack is walked.
 */

#ifndef STACK_WALK_CHECK_TEST_HPP
#define STACK_WALK_CHECK_TEST_HPP

#include "../TestSuite.hpp"

void registerStackWalkCheckTests(Testing::TestSuite& suite);

#endif  // STACK_WALK_CHECK_TEST_HPP
