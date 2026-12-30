// Tests of the kernel functions behind `List.sortBy` and `List.sortWith`: the order of the result, whether it holds
// Ints, Floats and Chars raw, and how many heap objects are made just to hold one of those.

#pragma once

#include "../IsolatedTestRunner.hpp"

/// Adds the tests to `suite`.
///
/// They need a process each, which `IsolatedTestCaseSuite` gives them. They reset the allocator, turn on the box census
/// and leave it on, and set `DirectCall::testDisabled`, which stays set if a test fails while it is.
void registerListSortKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
