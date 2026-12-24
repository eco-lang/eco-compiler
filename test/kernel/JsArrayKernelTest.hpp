#pragma once

#include "../IsolatedTestRunner.hpp"

/// Adds to `suite` the tests of how the JsArray kernel functions treat indices outside an array and the kinds of array
/// elements.
///
/// Except on Windows, two of the cases fork the process, so they should run in a process that holds nothing else.
/// `suite` runs each case in a process of its own.
void registerJsArrayKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
