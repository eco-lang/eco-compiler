#pragma once

#include "../TestSuite.hpp"

// StackMap (runtime/src/allocator/StackMap.cpp): the return-address index over LLVM stack map v3
// sections, checked against a model of synthetic sections (plans/startup-exit-cost.md).
extern Testing::TestCase testStackMapFindsEveryRecordOfSyntheticSections;
extern Testing::TestCase testStackMapRejectsMalformedHeaders;
