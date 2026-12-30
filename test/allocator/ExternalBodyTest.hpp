#pragma once

#include "../TestSuite.hpp"

// A large String or Bytes can read memory that a host lends, instead of a copy. If the runtime gave that memory back
// too early, the value would read freed memory; if it did so twice or never, the host would free it twice or leak it.
// These tests guard against that.
//
// Such contents are an *external body* (ExternalBody.hpp), and giving the memory back means calling the host's release
// function. The tests follow external bodies through minor and major collections, promotion, a compaction, snapshots
// and builders, and most of them count the releases. ExternalBodyTest.cpp lists what each test checks.
//
// Each test is meant to run in a process of its own. Some read process-wide state, such as the queue of releases and
// the number of live buffers, and one forks children, one of which is expected to abort.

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
