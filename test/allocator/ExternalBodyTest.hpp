#pragma once

#include "../TestSuite.hpp"

// External bodies (plans/native-port-values.md step 9, HEAP_097): large Strings and Bytes that read memory a host
// lends, through minor and major collections, promotion and compaction, snapshots, builders and the release queue.
// Run in an isolated (forked) suite: the ECO_CHECK_LENT case ends its child process on purpose.

extern Testing::TestCase testExternalYoungDeath;
extern Testing::TestCase testExternalKeptThroughCollections;
extern Testing::TestCase testExternalCompaction;
extern Testing::TestCase testExternalString;
extern Testing::TestCase testExternalSnapshotShares;
extern Testing::TestCase testExternalSnapshotHandOver;
extern Testing::TestCase testExternalBuilderLent;
extern Testing::TestCase testExternalReleaseOnHostThread;
extern Testing::TestCase testExternalCheckLent;
extern Testing::TestCase testExternalPressure;
