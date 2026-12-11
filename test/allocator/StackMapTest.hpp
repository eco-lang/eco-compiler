/**
 * Tests for the stack map table (runtime/src/allocator/StackMap.hpp, plans/lazy-stackmap-index.md): sections
 * built byte by byte in the LLVM v3 format are indexed lazily, every record is found at its return address with
 * the locations written, and absent addresses are not found.
 */

#ifndef STACK_MAP_TEST_HPP
#define STACK_MAP_TEST_HPP

#include "../TestSuite.hpp"

void registerStackMapTests(Testing::TestSuite& suite);

#endif // STACK_MAP_TEST_HPP
