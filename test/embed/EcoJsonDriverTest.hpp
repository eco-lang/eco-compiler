// Declares the test suite for the JSON driver of the test hosts, test/support/EcoJsonDriver.hpp, which converts between
// JSON text and typed Elm values. EcoJsonDriverTest.cpp says what the tests check.

#ifndef ECO_JSON_DRIVER_TEST_HPP
#define ECO_JSON_DRIVER_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of EcoJsonDriverTest.cpp to `suite`. They use the process's one Elm heap, and each resets it when it
/// starts.
void registerEcoJsonDriverTests(Testing::TestSuite& suite);

#endif // ECO_JSON_DRIVER_TEST_HPP
