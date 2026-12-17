#ifndef MARKDOWN_TREE_TEST_HPP
#define MARKDOWN_TREE_TEST_HPP

#include "../TestSuite.hpp"

// elm-explorations/markdown's kernel (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md): the parse to a
// plain C++ tree (elm-explorations-kernel/src/markdown/MarkdownTree.cpp, md4c), one case per row of the plan's
// M2 table, marked's smartypants rules, and the heap copy (MarkdownExports.cpp) under collections, printed by
// HtmlWriter.
void registerMarkdownTreeTests(Testing::TestSuite& suite);

#endif  // MARKDOWN_TREE_TEST_HPP
