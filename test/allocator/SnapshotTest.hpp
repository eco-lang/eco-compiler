// Lets the test program add the tests of snapshot space to one of its suites. SnapshotTest.cpp holds the tests and says
// what they cover.

#ifndef SNAPSHOT_TEST_HPP
#define SNAPSHOT_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of `snapshot::retain` and `snapshot::materialize` to `suite`. The tests share the process's one
/// `Allocator`, which each of them resets first.
void registerSnapshotTests(Testing::TestSuite& suite);

#endif // SNAPSHOT_TEST_HPP
