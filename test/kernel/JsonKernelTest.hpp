#ifndef JSON_KERNEL_TEST_HPP
#define JSON_KERNEL_TEST_HPP

#include "../TestSuite.hpp"

// Native elm/json kernel tests (plans/json-value-native-representation.md, HEAP_093): the parser against
// JSON.parse's answers, the writer against JSON.stringify's, the one Value representation built by both the
// parser and Json.Encode, JSON equality and the value hash, and parsing and building under GC pressure.
void registerJsonKernelTests(Testing::TestSuite& suite);

#endif  // JSON_KERNEL_TEST_HPP
