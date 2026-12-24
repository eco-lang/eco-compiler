#pragma once

// Tests of the kernel functions behind elm/regex, called directly from C++ for the behaviour that the output of an Elm
// program would rarely show.

#include "../IsolatedTestRunner.hpp"

/// Adds the Regex kernel's test cases to `suite`: what `replaceAtMost` and `splitAtMost` return when the regex engine
/// gives up, what becomes of an exception thrown by a replacer, and the reuse of compiled patterns.
///
/// Each case sets up the process's one allocator afresh, two of them with the legacy nursery. `suite` runs each case in
/// a process of its own.
void registerRegexKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
