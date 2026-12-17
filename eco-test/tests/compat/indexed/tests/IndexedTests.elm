module IndexedTests exposing (suite, emptySuite, suiteTest, emptySuiteTest)

{-| An `IndexedSuite` of 1,000 tests, with failures and one fuzz test per 100, and an empty suite.

eco-test runs `suite` and `emptySuite` by index; elm-test-rs runs `suiteTest` and `emptySuiteTest`, the same suites
through `Test.Indexed.toTest` (compare.py exposes one pair or the other, and gives elm-test-rs a copy of
`Test.Indexed`). The fuzz tests pass, or fail on every input, whatever is drawn (ruling M2).
-}

import Compat
import Expect
import Fuzz
import Test exposing (Test)
import Test.Indexed exposing (IndexedSuite)


suite : IndexedSuite
suite =
    Test.Indexed.indexed "numbers" 1000 <|
        \i ->
            if modBy 100 i == 0 then
                if modBy 200 i == 0 then
                    Test.fuzz (Fuzz.intRange 0 i) "fuzz, passes" (\n -> Expect.atMost i n)

                else
                    Test.fuzz (Fuzz.intRange (i + 1) (i + 50)) "fuzz, fails" (\n -> Expect.atMost i n)

            else if modBy 97 i == 0 then
                Test.test "fails" (\_ -> Expect.equal (Compat.double i) (i + 1))

            else
                Test.test "doubles" (\_ -> Expect.equal (Compat.double i) (i + i))


emptySuite : IndexedSuite
emptySuite =
    Test.Indexed.indexed "empty" 0 (\_ -> Test.test "never" (\_ -> Expect.pass))


suiteTest : Test
suiteTest =
    Test.Indexed.toTest suite


emptySuiteTest : Test
emptySuiteTest =
    Test.Indexed.toTest emptySuite
