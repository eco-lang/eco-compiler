//===- FixtureResults.hpp - The results of the report fixture ----------------===//
//
// The tests of the supervisor's reports need a run whose results are known in advance. This table is that run: the 13
// tests of the Elm module tests/unit/fixture/tests/FixtureTests.elm, each with the result it should give. The program
// that plays the results (FakeWorker.cpp, with --fixture) and the test that checks the reports made from them
// (SupervisorTest.cpp) both read it, so the two agree without an Elm program being compiled or run.
//
// Because both sides read the table, those tests cannot show that it matches FixtureTests.elm or what a real worker
// sends: a wrong result would be played and expected alike. `FixtureTest::given` is only played, not checked. A change
// to FixtureTests.elm that adds, removes or reorders tests, or alters something this table holds, has to be repeated
// here. The table in tests/supervisor/run-supervisor-tests.py, which runs the Elm module with real workers, has the
// same tests but holds less about each. It needs the change too, as far as it holds what changed.
//
// A test's id is its index in the table, and the table is in the order of FixtureTests.elm. SupervisorTest.cpp picks
// tests 7 and 9 by id, so a test inserted before them changes which tests it picks.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_UNIT_FIXTURE_RESULTS_H
#define ECO_TEST_UNIT_FIXTURE_RESULTS_H

#include <optional>
#include <string>
#include <vector>

namespace Elm::EcoTest::Fixture {

/// The outcome of a fixture test.
enum class Outcome { Pass, Fail, Todo };

/// One test of FixtureTests.elm and the result it should give.
struct FixtureTest {
    std::vector<std::string> labels;  ///< Innermost first. A todo has only those of the suites around it.
    Outcome outcome;
    /// The text of the todo, or of the failure as the plain console report words it, not indented. The text of test 11,
    /// "list differs", lacks the sentence about the first difference that the report ends it with. Empty for a pass.
    std::string message;
    std::optional<std::string> given;  ///< The input a fuzz test failed on. Empty for any other result.
    std::string log;                  ///< What the test writes with `Debug.log`, newlines included. Empty if nothing.
};

/// Returns the fixture's tests, in id order. The reference is to a static object, valid until the program's static
/// objects are destroyed.
inline const std::vector<FixtureTest>& fixtureTests() {
    static const std::vector<FixtureTest> tests = {
        {{"passes", "Fixture"}, Outcome::Pass, "", std::nullopt, ""},
        {{"fails on equality", "Fixture"}, Outcome::Fail, "4\n╷\n│ Expect.equal\n╵\n5", std::nullopt, ""},
        {{"fails with a message", "Fixture"}, Outcome::Fail, "a custom \"quoted\" message\non two lines",
         std::nullopt, ""},
        {{"logs then fails", "Fixture"}, Outcome::Fail, "6\n╷\n│ Expect.equal\n╵\n0", std::nullopt,
         "the value: 6\n"},
        {{"logs then passes", "Fixture"}, Outcome::Pass, "", std::nullopt, "seen: 6\n"},
        {{"Fixture"}, Outcome::Todo, "write this test", std::nullopt, ""},
        {{"inner passes", "nested", "Fixture"}, Outcome::Pass, "", std::nullopt, ""},
        {{"inner fails <xml> & 'quotes'", "nested", "Fixture"}, Outcome::Fail, "2\n╷\n│ Expect.lessThan\n╵\n1",
         std::nullopt, ""},
        {{"deepest passes", "deeper", "nested", "Fixture"}, Outcome::Pass, "", std::nullopt, ""},
        {{"fuzz passes", "Fixture"}, Outcome::Pass, "", std::nullopt, ""},
        {{"fuzz fails on every input", "Fixture"}, Outcome::Fail, "0\n╷\n│ Expect.lessThan\n╵\n0",
         std::string("0"), ""},
        {{"list differs", "Fixture"}, Outcome::Fail, "1, 2, 4\n╷\n│ Expect.equalLists\n╵\n1, 2, 3", std::nullopt,
         ""},
        {{"ünïcödé → label 🎉", "Fixture"}, Outcome::Pass, "", std::nullopt, ""},
    };
    return tests;
}

} // namespace Elm::EcoTest::Fixture

#endif // ECO_TEST_UNIT_FIXTURE_RESULTS_H
