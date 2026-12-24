// Tests of the box census, a count of the heap objects made just to hold one Int, Float or Char, as the runtime's
// boxing functions report them: which calls it counts, and whether the file it writes agrees with its totals.

#pragma once

#include "../IsolatedTestRunner.hpp"

/// Adds the tests to `suite`, or nothing on Windows.
///
/// They turn on the box census, which nothing turns off again. `IsolatedTestCaseSuite` runs each test in a process of
/// its own, so they do not leave the census on for other tests.
void registerBoxCensusTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
