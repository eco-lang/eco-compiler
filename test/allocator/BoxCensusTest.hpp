#pragma once

#include "../IsolatedTestRunner.hpp"

// The box census's hooks (plans/primitive-boxing-elimination.md step 0): every boxing helper counts once per box,
// nothing else counts, and the stack table adds up to the counters. Isolated: the census, once on, stays on.
void registerBoxCensusTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
