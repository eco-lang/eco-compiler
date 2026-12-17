//===- FixtureResults.hpp - The results of the report fixture ----------------===//
//
// The 13 tests of tests/unit/fixture/tests/FixtureTests.elm with the result each gives under elm-test-rs: labels,
// outcome, failure text, fuzz input and Debug.log text. eco-test-fake-worker --fixture plays them (FakeWorker.cpp);
// SupervisorTest.cpp checks every report of that run against them. The failure texts are the console's (what
// elm-test-runner's ConsoleColor shows for each failure); the other reports carry the same text in their own form.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_UNIT_FIXTURE_RESULTS_H
#define ECO_TEST_UNIT_FIXTURE_RESULTS_H

#include <optional>
#include <string>
#include <vector>

namespace Elm::EcoTest::Fixture {

// A test's outcome, as elm-test-rs reports it.
enum class Outcome { Pass, Fail, Todo };

/**
 * One test of tests/unit/fixture/tests/FixtureTests.elm, in id order.
 */
struct FixtureTest {
    std::vector<std::string> labels;  // Innermost first, as the worker protocol holds them.
    Outcome outcome;
    std::string message;              // The failure's text, or the todo's.
    std::optional<std::string> given;  // A fuzz failure's input.
    std::string log;                  // The Debug.log text the test writes ("" for none).
};

// The fixture's tests, in id order (the order of FixtureTests.elm).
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
