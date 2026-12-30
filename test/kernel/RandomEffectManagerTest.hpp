#pragma once

#include "../IsolatedTestRunner.hpp"

// The Random effect manager (RandomEffectManager.cpp) across minor GCs: its registrar, and its closures.
// Each case initializes its own allocator: spawned child.
void registerRandomEffectManagerTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
