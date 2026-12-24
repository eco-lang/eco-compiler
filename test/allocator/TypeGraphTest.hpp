// Registration of the tests in `TypeGraphTest.cpp`. They check the C++ code that reads and builds Elm values with the
// help of the program's type graph, the runtime's table of its types, so that the pieces agree on how a value is
// stored.

#ifndef TYPE_GRAPH_TEST_HPP
#define TYPE_GRAPH_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the type graph, elm/core container and Dynamic tests to `suite`.
void registerTypeGraphTests(Testing::TestSuite& suite);

#endif // TYPE_GRAPH_TEST_HPP
