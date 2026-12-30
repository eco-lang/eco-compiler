// Tests of the hash slot of a String, the 32-bit field in which the runtime caches the hash state of the String's
// units. `StringHashSlotTest.cpp` says what they check.

#ifndef STRING_HASH_SLOT_TEST_HPP
#define STRING_HASH_SLOT_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of String hash slots to `suite`.
void registerStringHashSlotTests(Testing::TestSuite& suite);

#endif // STRING_HASH_SLOT_TEST_HPP
