#pragma once

#include "../TestSuite.hpp"

// Tests that a minor collection whose survivors nearly fill the nursery still leaves room for the largest object below
// the large-object threshold, and that a nursery too small to promise this is rejected.
extern Testing::TestCase testNurseryLogJamRegion;
extern Testing::TestCase testNurseryLogJamLegacy;
extern Testing::TestCase testNurseryReserveRule;
