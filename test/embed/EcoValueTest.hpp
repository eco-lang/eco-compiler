// Declares the test suite for the C API through which a host program reads Elm values and asks about their types.
// EcoValueTest.cpp says what the tests check.

#ifndef ECO_VALUE_TEST_HPP
#define ECO_VALUE_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of EcoValueTest.cpp to `suite`.
void registerEcoValueTests(Testing::TestSuite& suite);

#endif // ECO_VALUE_TEST_HPP
