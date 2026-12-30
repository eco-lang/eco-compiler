// Native programs run elm/json on C++ kernels, which must read and write JSON as JavaScript does, apart from an Int's
// 64 bits, and keep their heap words right while the collector moves objects. A fault there would give a program a
// wrong value or a damaged heap. These tests run the kernels in this process, without a compiled program. They cover
// the parser, the writer, the Json.Encode builders, some decoders, `==` and the value hash on Json.Values, and the
// views that `Json.Auto` makes. JsonKernelTest.cpp lists what each test checks.

#ifndef JSON_KERNEL_TEST_HPP
#define JSON_KERNEL_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests J1 to J10 to `suite`. When run, each resets the process's Elm heap, except J6, which uses none.
void registerJsonKernelTests(Testing::TestSuite& suite);

#endif  // JSON_KERNEL_TEST_HPP
