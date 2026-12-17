// See StackWalkCheckTest.hpp.

#include "StackWalkCheckTest.hpp"

#include "TestHelpers.hpp"
#include "../../runtime/src/allocator/StackWalkCheck.hpp"

#include <string>

using namespace Elm::StackWalkCheck;
using Elm::StackUnwind::WalkEnd;

namespace {

Trace sample() {
    Trace t;
    for (uintptr_t i = 0; i < 5; ++i) t.recordFrames.push_back(Frame{0x1000 + i, 0x7000 + 16 * i, 0x7008 + 16 * i});
    for (uintptr_t i = 0; i < 4; ++i) t.slots.push_back(reinterpret_cast<void*>(0x9000 + 8 * i));
    t.end = WalkEnd::Floor;
    t.endIp = 0x2000;
    return t;
}

bool reports(const Trace& a, const Trace& b, const std::string& what) {
    const auto d = firstDifference(a, b);
    return d.has_value() && d->find(what) != std::string::npos;
}

// C1: equal traces give no difference.
void test_equal_traces() {
    TEST_ASSERT(!firstDifference(sample(), sample()).has_value());
}

// C2: a different sp at frame 3 is reported as record frame 3.
void test_different_sp() {
    Trace b = sample();
    b.recordFrames[3].sp += 16;
    TEST_ASSERT(reports(sample(), b, "record frame 3"));
}

// C3: an extra frame, a missing slot and a different slot are each reported.
void test_extra_frame_and_slots() {
    Trace extra = sample();
    extra.recordFrames.push_back(Frame{0x3000, 0x8000, 0x8008});
    TEST_ASSERT(reports(sample(), extra, "record frame count"));
    Trace missing = sample();
    missing.slots.pop_back();
    TEST_ASSERT(reports(sample(), missing, "slot count"));
    Trace other = sample();
    other.slots[2] = reinterpret_cast<void*>(0x9ff0);
    TEST_ASSERT(reports(sample(), other, "slot 2"));
}

// C4: Floor against Outermost is equal; NoInfo against Outermost is a difference.
void test_ends() {
    Trace a = sample(), b = sample();
    a.end = WalkEnd::Floor;
    b.end = WalkEnd::Outermost;
    TEST_ASSERT(!firstDifference(a, b).has_value());
    a.end = WalkEnd::NoInfo;
    TEST_ASSERT(reports(a, b, "end"));
    b.end = WalkEnd::NoInfo;
    TEST_ASSERT(!firstDifference(a, b).has_value());
    b.endIp += 1;
    TEST_ASSERT(reports(a, b, "end"));
}

// C5: classifyWalkEnd.
void test_classify() {
    TEST_ASSERT(classifyWalkEnd(WalkEnd::NoInfo, true, true, false) == EndVerdict::FatalEarly);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::NoInfo, false, true, false) == EndVerdict::Accept);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::NoInfo, true, false, false) == EndVerdict::Accept);   // production unwinder
    TEST_ASSERT(classifyWalkEnd(WalkEnd::NoInfo, true, false, true) == EndVerdict::FatalEarly);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Corrupt, false, true, false) == EndVerdict::FatalCorrupt);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Floor, true, true, false) == EndVerdict::Accept);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, false, false, false) == EndVerdict::Accept);
    // 08 review W1: with the floor set, the frames above it exist and none has a return address of 0, so a walk
    // that leaves an outermost frame below it ended early, like NoInfo.
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, true, true, false) == EndVerdict::FatalEarly);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, true, false, true) == EndVerdict::FatalEarly);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, true, false, false) == EndVerdict::Accept);   // production unwinder
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, false, true, false) == EndVerdict::Accept);
}

// C6: Forbidden is fatal for every walk.
void test_forbidden() {
    for (int f = 0; f < 8; ++f)
        TEST_ASSERT(classifyWalkEnd(WalkEnd::Forbidden, f & 1, (f & 2) != 0, (f & 4) != 0) ==
                    EndVerdict::FatalForbidden);
    Trace a = sample(), b = sample();
    a.end = b.end = WalkEnd::Forbidden;
    TEST_ASSERT(firstDifference(a, b).has_value());
}

}  // namespace

void registerStackWalkCheckTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("StackWalkCheck: equal traces agree (C1)", test_equal_traces));
    suite.add(Testing::TestCase("StackWalkCheck: a different sp names its record frame (C2)", test_different_sp));
    suite.add(Testing::TestCase("StackWalkCheck: extra frames and slot differences are reported (C3)",
                                test_extra_frame_and_slots));
    suite.add(Testing::TestCase("StackWalkCheck: Floor and Outermost agree, NoInfo does not (C4)", test_ends));
    suite.add(Testing::TestCase("StackWalkCheck: classifyWalkEnd (C5)", test_classify));
    suite.add(Testing::TestCase("StackWalkCheck: Forbidden is always fatal (C6)", test_forbidden));
}
