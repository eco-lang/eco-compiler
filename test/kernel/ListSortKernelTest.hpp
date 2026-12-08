#pragma once

#include "../IsolatedTestRunner.hpp"

// `List.sortBy` and `List.sortWith` box no element (plans/primitive-boxing-elimination.md step 1): Int, Float,
// Char and String lists, through DirectCall and through the general path, counted by the box census. Isolated:
// the census, once on, stays on.
void registerListSortKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
