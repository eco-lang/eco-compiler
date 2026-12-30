// Declares the function that registers the tests of eco/experimental's tensor operations. TensorOpsTest.cpp says what
// the tests check.

#ifndef TENSOR_OPS_TEST_HPP
#define TENSOR_OPS_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the test cases of the tensor operations to `suite`. The last of them resets the allocator, which destroys the
/// Elm heap of every thread.
void registerTensorOpsTests(Testing::TestSuite& suite);

#endif // TENSOR_OPS_TEST_HPP
