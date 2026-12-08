#pragma once

#include "../IsolatedTestRunner.hpp"

// composeTaggers (runtime/src/platform/ClosureCall.hpp, plans/primitive-boxing-zero.md §3.4): the composed tagger
// takes its argument in the inner tagger's parameter kind and returns in the outer tagger's result kind, and calling
// it makes no box. Isolated: it turns the box census on.
void registerComposeTaggersTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
