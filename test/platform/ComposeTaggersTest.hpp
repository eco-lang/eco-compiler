// The registration of the `composeTaggers` tests. ComposeTaggersTest.cpp says what they check.

#pragma once

#include "../IsolatedTestRunner.hpp"

/// Adds to `suite` the tests that a closure made by `composeTaggers` (`ClosureCall.hpp`) can be called without boxing
/// the Ints and Floats that pass through it.
///
/// They run isolated, each in a process of its own, because they turn the box census on and do not turn it off.
void registerComposeTaggersTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
