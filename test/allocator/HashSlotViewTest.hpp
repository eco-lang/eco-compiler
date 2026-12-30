// Lets the test program run the tests of `Hash.Hashed` values that are views: an object's own word with one more bit
// set, where the object stores its own hash.
#pragma once

#include "../TestSuite.hpp"

/// Adds the tests of objects with a hash slot, and of `Hashed` views of them, to `suite`.
void registerHashSlotViewTests(Testing::TestSuite& suite);
