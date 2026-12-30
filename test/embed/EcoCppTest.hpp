// Tests of eco_embed.hpp, the C++ layer through which a host process that embeds an Elm program reads and builds its
// values. This header lets the test program register them; EcoCppTest.cpp says what they check.

#ifndef ECO_CPP_TEST_HPP
#define ECO_CPP_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of the C++ value layer to `suite`. They use the process's one Elm heap, and each resets it when it
/// starts.
void registerEcoCppTests(Testing::TestSuite& suite);

#endif // ECO_CPP_TEST_HPP
