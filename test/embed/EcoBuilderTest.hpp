// Tests of the builder functions of eco_embed.h, with which a host process that embeds an Elm program makes typed
// values for it. This header lets the test program register them; EcoBuilderTest.cpp says what they check.

#ifndef ECO_BUILDER_TEST_HPP
#define ECO_BUILDER_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the builder tests to `suite`. They use the process's one Elm heap, and each resets it when it starts.
void registerEcoBuilderTests(Testing::TestSuite& suite);

#endif // ECO_BUILDER_TEST_HPP
