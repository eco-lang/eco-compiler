/**
 * Unit tests of elm-explorations/linear-algebra's MJS kernel
 * (elm-explorations-kernel/src/linear-algebra/MJSExports.cpp,
 * plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-tensor.md step 6): every export against the bits
 * MJS.js computes on node, the FMA canary, record slot orders, PermanentSpace operands, and collections
 * between operand read and result write.
 */

#ifndef MJS_KERNEL_TEST_HPP
#define MJS_KERNEL_TEST_HPP

#include "../TestSuite.hpp"

void registerMJSKernelTests(Testing::TestSuite& suite);

#endif // MJS_KERNEL_TEST_HPP
