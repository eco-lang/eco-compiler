// The hash of a String can be composed from the stored states of its parts instead of being read from its text, and a
// mistake there could give two equal Strings different hashes. This header declares the function that registers the
// tests of that composing, of the CRC32C it rests on, and of the hash of a String in its various forms.

#ifndef STRING_HASH_COMPOSE_TEST_HPP
#define STRING_HASH_COMPOSE_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of composed String hashes to `suite`.
void registerStringHashComposeTests(Testing::TestSuite& suite);

#endif // STRING_HASH_COMPOSE_TEST_HPP
