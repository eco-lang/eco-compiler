module IndexedTests exposing (suite, emptySuite, suiteTest, emptySuiteTest)

{-| Checks that eco-test gives the tests of an `IndexedSuite`, which it builds one index at a time,
the outcomes that elm-test-rs gives the same tests in an ordinary `Test`.

There are two suites, one of 1,000 tests and one of none. eco-test runs `suite` and `emptySuite` by
index. elm-test-rs does not know indexed suites, so it runs `suiteTest` and `emptySuiteTest`, the
same suites through `Test.Indexed.toTest`. `eco-test/tests/compat/compare.py` makes the module
expose one pair or the other, and gives elm-test-rs a copy of `Test.Indexed`.

The two runners can draw different fuzz inputs for one seed: native and JVM workers draw other
inputs than JavaScript. Each fuzz test here therefore passes on every input or fails on every input.

-}

import Compat
import Expect
import Fuzz
import Test exposing (Test)
import Test.Indexed exposing (IndexedSuite)


{-| A suite of 1,000 tests that mixes passing and failing ones. Every hundredth index is a fuzz
test, passing at even hundreds and failing at odd ones. The other multiples of 97 are failing unit
tests, and the rest are passing unit tests.
-}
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


{-| A suite of size 0. It counts as one failing test, because `Test.Indexed.toTest` makes it an
empty `Test.concat`.
-}
emptySuite : IndexedSuite
emptySuite =
    Test.Indexed.indexed "empty" 0 (\_ -> Test.test "never" (\_ -> Expect.pass))


{-| The tests of `suite` as one ordinary `Test`, for elm-test-rs.
-}
suiteTest : Test
suiteTest =
    Test.Indexed.toTest suite


{-| `emptySuite` as an ordinary `Test`, for elm-test-rs.
-}
emptySuiteTest : Test
emptySuiteTest =
    Test.Indexed.toTest emptySuite
