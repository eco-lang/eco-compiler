#ifndef MARKDOWN_TREE_TEST_HPP
#define MARKDOWN_TREE_TEST_HPP

#include "../TestSuite.hpp"

/// Adds the tests of elm-explorations/markdown's native kernel to `suite`: the parse of markdown to a C++ tree, and the
/// copy of that tree to the Elm heap as virtual-dom nodes.
void registerMarkdownTreeTests(Testing::TestSuite& suite);

#endif  // MARKDOWN_TREE_TEST_HPP
