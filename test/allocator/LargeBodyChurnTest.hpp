#pragma once

#include "../TestSuite.hpp"

// A program that mostly makes large Strings and Bytes puts little in the nursery, so it could fill memory with dead
// contents before a collection ran. These tests check what keeps the collector running for such a program: minor
// collections requested by the amount allocated outside the nursery, and the early end of a mark cycle that has put off
// freeing too much. They also check the settings of both. LargeBodyChurnTest.cpp lists what each test checks.
//
// The tests that allocate should each run in a process of their own, because the runtime aborts when it cannot allocate
// a large body.

extern Testing::TestCase testLargeBodyChurnRunsMinors;
extern Testing::TestCase testLargeBodyPromotedGarbageRunsMajors;
extern Testing::TestCase testLargeBodyRecoveryWithoutBudget;
extern Testing::TestCase testLargeBodyBudgetZeroIsOff;
extern Testing::TestCase testDirectAllocMinorBudgetConfig;
extern Testing::TestCase testDeferredFinishBoundsCycle;
extern Testing::TestCase testDeferredFinishDeterministic;
extern Testing::TestCase testDeferredFinishConfig;
