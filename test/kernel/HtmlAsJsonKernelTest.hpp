#ifndef HTML_AS_JSON_KERNEL_TEST_HPP
#define HTML_AS_JSON_KERNEL_TEST_HPP

#include "../TestSuite.hpp"

// elm-explorations/test's HtmlAsJson kernel (elm-explorations-kernel/src/test/HtmlAsJsonExports.cpp,
// plans/eco-0.3.0-elm-explorations-05-test-kernels.md Design 2): the JSON shape of each node and
// attribute kind, written out with Json.encode, and a wide tree converted under repeated collections.
void registerHtmlAsJsonKernelTests(Testing::TestSuite& suite);

#endif  // HTML_AS_JSON_KERNEL_TEST_HPP
