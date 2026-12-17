#pragma once

#include "../TestSuite.hpp"

// Checks eco::checkStatepointFramePointers (runtime/src/codegen/EcoBackend.h, HEAP_101,
// plans/eco-run-jit-08-jit-frame-walk.md step 1): a defined function that contains a gc.statepoint must carry
// "frame-pointer"="all", or object emission fails with a [gc-fp] error naming it.
void registerStatepointFramePointerTests(Testing::TestSuite& suite);
