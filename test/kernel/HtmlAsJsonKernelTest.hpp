// The tests of `toJson` and `attributeToJson`, two of the native `HtmlAsJson` kernels, for the test binary's `main` to
// register. The source file says what they check.

#ifndef HTML_AS_JSON_KERNEL_TEST_HPP
#define HTML_AS_JSON_KERNEL_TEST_HPP

#include "../TestSuite.hpp"

/// Adds to `suite` the tests of the kernels that turn an `Html` node or attribute into JSON for elm-explorations/test:
/// the JSON text of several kinds of node, of several kinds of attribute, and of a wide tree converted in a nursery
/// that starts small and may grow. Event handlers and nodes made with `Html.map` are not among them.
void registerHtmlAsJsonKernelTests(Testing::TestSuite& suite);

#endif  // HTML_AS_JSON_KERNEL_TEST_HPP
