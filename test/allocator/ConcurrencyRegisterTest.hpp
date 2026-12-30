#pragma once

#include "../TestSuite.hpp"

// Regression tests for garbage collector faults, most of which show only after a particular order of events. Each
// fault has an id, "CR-0NN", which is part of its tests' names, so `--filter CR-0NN` runs the tests of one. The script
// run_register_guards.sh relies on the ids too: it filters on "CR-0", and on "CR-028" and "CR-036" in a validate
// build, so a name must keep its id.
//
// The tests are listed by fault. A "control" is a run in which the danger is absent, or the protection is switched off,
// for comparison. ConcurrencyRegisterTest.cpp describes the faults, how the tests judge them, and which tests stop
// early because large objects are placed where the fault cannot arise.

// CR-011: the bit layout of forward words.
extern Testing::TestCase testForwardWordMatchesBitfields;

// CR-018: the flip of an empty block to a large one, after allocation into the block. Both stop early.
extern Testing::TestCase testCR018EmptyBlockFlipKeepsLiveCells;
extern Testing::TestCase testCR018Control;

// CR-017: a mark cycle that starts by reading a dead young object.
extern Testing::TestCase testCR017RegionT0WalkSkipsFreedCellK1;
extern Testing::TestCase testCR017RegionT0WalkSkipsFreedCellK2;
/// Checks nothing without `ECO_HEAP_VALIDATE`.
extern Testing::TestCase testHeap074Tripwire;

// CR-025: what counts as inside a pause.
extern Testing::TestCase testCR025GangMemberStallInPause;

// CR-029: a small request cut from a mixed block.
extern Testing::TestCase testCR029BagRungSizeClassedBitmap;
extern Testing::TestCase testCR029BagRungSizeClassedLegacy;

// CR-014: a sweep that ends inside a parallel promotion.
extern Testing::TestCase testCR014TailShrinkN2;
extern Testing::TestCase testCR014TailShrinkN1;
extern Testing::TestCase testCR014TailReleasesStashedBlock;
extern Testing::TestCase testCR014TailReissueDoubleAlloc;

// CR-001: a cell taken from a free list before the sweep ends and filled in after it.
extern Testing::TestCase testCR001Recount;
extern Testing::TestCase testCR001Release;
extern Testing::TestCase testCR001RecountTail;
extern Testing::TestCase testCR001ReleaseTail;

// CR-016: the flip against cells that a promotion worker holds.
extern Testing::TestCase testCR016FlipChunk;
extern Testing::TestCase testCR016FlipStash;

// CR-028: the check that a swept block parses. Checks nothing without `ECO_HEAP_VALIDATE`.
extern Testing::TestCase testCR028V11ParsesPoppedCell;

// CR-037: a young large object at a freed body's address. All three stop early.
extern Testing::TestCase testCR037ReusedYlosK1;
extern Testing::TestCase testCR037ReusedYlosK2;
extern Testing::TestCase testCR037Control;

// CR-017 R1 and R2: the same fault through a large body, and through a reused page. The R1 tests stop early.
extern Testing::TestCase testCR017R1YlosIntoGreyedCell;
extern Testing::TestCase testCR017R1Control;
extern Testing::TestCase testCR017R1YlosIntoGreyedCellK2;
extern Testing::TestCase testCR017R1ControlK2;
extern Testing::TestCase testCR017R2MarkOnFreeCell;
extern Testing::TestCase testCR017R2Control;

// CR-007: a page request that may not wait for a helper job.
extern Testing::TestCase testCR007CapFallback;

// CR-012: more than one heap. (a) to (c) pass while a known, accepted interference between two heaps lasts.
extern Testing::TestCase testCR012aFinishTrigger;
extern Testing::TestCase testCR012bFreeList;
extern Testing::TestCase testCR012cDecommitClock;
extern Testing::TestCase testCR012dPopulateWindow;
/// Passes when the child process aborts.
extern Testing::TestCase testCR012Forbid;
extern Testing::TestCase testCR012OptIn;
extern Testing::TestCase testCR012Sequential;
extern Testing::TestCase testCR012dSequential;

// CR-033: an object that leaves an 8-byte tail in its page.
extern Testing::TestCase testCR033FreshPageTailParses;
extern Testing::TestCase testCR033Control;
extern Testing::TestCase testCR033LegacySweepS1;
extern Testing::TestCase testCR033S1Control;

// CR-035: the large-object index after a flip. All three stop early.
extern Testing::TestCase testCR035StaleIndexAtFlip;
extern Testing::TestCase testCR035LostObject;
extern Testing::TestCase testCR035PreconditionGone;

// CR-036: a block released and issued again. The IM5 tests check nothing without `ECO_HEAP_VALIDATE`.
extern Testing::TestCase testCR036ReissueWitness;
extern Testing::TestCase testCR036Im5SeesReissue;
extern Testing::TestCase testCR036Im5Control;

// CR-038 and CR-039: references held by dead young large objects.
extern Testing::TestCase testCR038DeadYlosSlotIntoRetired;
extern Testing::TestCase testCR038Control;
extern Testing::TestCase testCR039DeadYlosGreysFreedYlos;
extern Testing::TestCase testCR039Control;
