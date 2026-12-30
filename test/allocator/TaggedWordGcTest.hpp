// Lets the test program run the tests of tagged words: references to heap objects that also carry the index of an Elm
// constructor.
#pragma once

#include "../TestSuite.hpp"

/// Adds the tests that collections, CAF promotion, `==` and `FNV.hash` respect the constructor index in a heap word to
/// `suite`.
void registerTaggedWordGcTests(Testing::TestSuite& suite);
