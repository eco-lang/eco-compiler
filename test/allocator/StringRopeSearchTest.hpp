// The tests of searching Strings that are ropes: the walk over a rope's segments, the searches built on it, and the
// cache of flat copies that a repeated search uses.

#ifndef STRING_ROPE_SEARCH_TEST_HPP
#define STRING_ROPE_SEARCH_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests to `suite`, in a fixed order. The one of the search kernels is added only on x86-64.
void registerStringRopeSearchTests(Testing::TestSuite& suite);

#endif // STRING_ROPE_SEARCH_TEST_HPP
