// The tests of tensors, the heap objects of type `ElmTensor`: their layout, how they fare under collection and copying,
// and how they compare, hash and print.

#ifndef TENSOR_OBJECT_TEST_HPP
#define TENSOR_OBJECT_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tensor tests to `suite`.
void registerTensorObjectTests(Testing::TestSuite& suite);

#endif // TENSOR_OBJECT_TEST_HPP
