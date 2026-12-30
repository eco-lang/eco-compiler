// Lets the test program run the tests of `RootedSlots` and `RootedElems`, the growable lists in which C++ code keeps
// heap values across collections.

#ifndef ROOTED_SLOTS_TEST_HPP
#define ROOTED_SLOTS_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of `RootedSlots` and `RootedElems` to `suite`.
void registerRootedSlotsTests(Testing::TestSuite& suite);

#endif // ROOTED_SLOTS_TEST_HPP
