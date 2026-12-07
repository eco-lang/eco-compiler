/**
 * Tests for the kernel root buffers `RootedSlots` and `RootedElems` (runtime/src/allocator/RootedSlots.hpp):
 * `truncate` and `set`, under collections.
 */

#ifndef ROOTED_SLOTS_TEST_HPP
#define ROOTED_SLOTS_TEST_HPP

#include "../TestSuite.hpp"

void registerRootedSlotsTests(Testing::TestSuite& suite);

#endif // ROOTED_SLOTS_TEST_HPP
