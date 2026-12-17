/**
 * Unit tests of eco/experimental's tensor operations (experimental-kernel/src/eco-experimental/Tensor/
 * TensorOps.hpp and TensorExports.cpp; plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md):
 * the conversion table, element arithmetic, broadcasting, Gauss-Jordan and its FMA canary, the
 * reduction order, and kernel calls under collections.
 */

#ifndef TENSOR_OPS_TEST_HPP
#define TENSOR_OPS_TEST_HPP

#include "../TestSuite.hpp"

void registerTensorOpsTests(Testing::TestSuite& suite);

#endif // TENSOR_OPS_TEST_HPP
