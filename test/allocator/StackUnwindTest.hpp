/**
 * Tests for the stack walker's captured context (plans/native-port-values.md step 8.1): a walk from a context
 * captured in a frame that has since returned goes wrong, and one captured with `captureHere` in a live frame visits
 * that frame and then its callers.
 */

#ifndef STACK_UNWIND_TEST_HPP
#define STACK_UNWIND_TEST_HPP

#include "../TestSuite.hpp"

void registerStackUnwindTests(Testing::TestSuite& suite);

#endif // STACK_UNWIND_TEST_HPP
