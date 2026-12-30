// The entry point of the tests of the native kernel of elm-explorations/linear-algebra. One of them compares the result
// of each kernel function with the result recorded from the package's JavaScript kernel.

#ifndef MJS_KERNEL_TEST_HPP
#define MJS_KERNEL_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the cases of `MJSKernelTest.cpp` to `suite`.
void registerMJSKernelTests(Testing::TestSuite& suite);

#endif // MJS_KERNEL_TEST_HPP
