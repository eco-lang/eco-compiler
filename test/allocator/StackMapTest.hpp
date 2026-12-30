// Declares the function that puts the tests of the stack map table, `StackMap`, into a test suite. What they
// establish is set out in `StackMapTest.cpp`.

#ifndef STACK_MAP_TEST_HPP
#define STACK_MAP_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the stack map tests to `suite`. A test that the platform cannot run is left out, not added as a passing one.
void registerStackMapTests(Testing::TestSuite& suite);

#endif // STACK_MAP_TEST_HPP
