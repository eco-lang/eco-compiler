#include "StackWalkCheckTest.hpp"

#include "TestHelpers.hpp"
#include "../../runtime/src/allocator/StackWalkCheck.hpp"

#include <string>

using namespace Elm::StackWalkCheck;
using Elm::StackUnwind::WalkEnd;

namespace {

/// Returns a made-up trace of five record frames and four slots that ended at the floor. All calls return equal ones.
Trace sample() {
    Trace t;
    for (uintptr_t i = 0; i < 5; ++i) t.recordFrames.push_back(Frame{0x1000 + i, 0x7000 + 16 * i, 0x7008 + 16 * i});
    for (uintptr_t i = 0; i < 4; ++i) t.slots.push_back(reinterpret_cast<void*>(0x9000 + 8 * i));
    t.end = WalkEnd::Floor;
    t.endIp = 0x2000;
    return t;
}

/// Returns whether `firstDifference` finds a difference between `a` and `b` and its description contains `what`.
bool reports(const Trace& a, const Trace& b, const std::string& what) {
    const auto d = firstDifference(a, b);
    return d.has_value() && d->find(what) != std::string::npos;
}

/// Checks that two equal traces have no difference.
void test_equal_traces() {
    TEST_ASSERT(!firstDifference(sample(), sample()).has_value());
}

/// Checks that a changed `sp` in the frame at index 3 is reported as "record frame 3".
void test_different_sp() {
    Trace b = sample();
    b.recordFrames[3].sp += 16;
    TEST_ASSERT(reports(sample(), b, "record frame 3"));
}

/// Checks that an extra frame, a missing slot and a changed slot, each in a trace of its own, are reported as a frame
/// count, a slot count and "slot 2".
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

/// Checks that, at the same `endIp`, `Floor` agrees with `Outermost` and `NoInfo` does not, and that two `NoInfo` ends
/// agree at the same `endIp` and differ at another.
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

/// Checks the verdict of `classifyWalkEnd` on eleven combinations of an end and its flags. The flags are, in order,
/// whether a floor was set, whether the walk was a Fast one, which can leave a frame by its saved frame pointer and
/// return address, and whether it was made in check mode, in which a stack is walked twice so that the two walks can be
/// compared.
void test_classify() {
    TEST_ASSERT(classifyWalkEnd(WalkEnd::NoInfo, true, true, false) == EndVerdict::FatalEarly);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::NoInfo, false, true, false) == EndVerdict::Accept);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::NoInfo, true, false, false) == EndVerdict::Accept);   // unwinder, unchecked
    TEST_ASSERT(classifyWalkEnd(WalkEnd::NoInfo, true, false, true) == EndVerdict::FatalEarly);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Corrupt, false, true, false) == EndVerdict::FatalCorrupt);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Floor, true, true, false) == EndVerdict::Accept);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, false, false, false) == EndVerdict::Accept);
    // A floor must be set in a frame that still has a caller, so a walk that finds an outermost frame before it
    // reaches the floor stopped early, just as one that ended as `NoInfo` did.
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, true, true, false) == EndVerdict::FatalEarly);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, true, false, true) == EndVerdict::FatalEarly);
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, true, false, false) == EndVerdict::Accept);   // unwinder, unchecked
    TEST_ASSERT(classifyWalkEnd(WalkEnd::Outermost, false, true, false) == EndVerdict::Accept);
}

/// Checks that a `Forbidden` end is fatal under all eight combinations of the flags, and that two otherwise equal
/// traces that both ended that way are reported as different.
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
