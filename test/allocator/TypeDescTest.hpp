// The tests of type descriptors and their registration (`TypeDesc.hpp`), for the test runner to add to a suite. The
// file comment of `TypeDescTest.cpp` says what they check.

#ifndef TYPE_DESC_TEST_HPP
#define TYPE_DESC_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the type descriptor tests to `suite`: four, or three on Windows, where the test that forks is left out.
void registerTypeDescTests(Testing::TestSuite& suite);

#endif // TYPE_DESC_TEST_HPP
