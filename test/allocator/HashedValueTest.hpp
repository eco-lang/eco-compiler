// Lets the test program run the tests of `Hash.Hashed` values that are objects of their own, and of the hashes of deep
// values and of Bytes.

#ifndef HASHED_VALUE_TEST_HPP
#define HASHED_VALUE_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of `Hashed` wrappers, and of the hashes of deep values and of Bytes, to `suite`.
void registerHashedValueTests(Testing::TestSuite& suite);

#endif // HASHED_VALUE_TEST_HPP
