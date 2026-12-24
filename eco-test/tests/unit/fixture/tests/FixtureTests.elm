module FixtureTests exposing (suite)

{-| The report fixture: a small suite with the kinds of result and label that a report could get
wrong.

It has passes, a todo, nested groups, and failures by equality, by message, by comparison, by list
difference, by fuzzing and after a `Debug.log`. One label has characters that are special in XML,
and one has non-ASCII text.

`eco-test/tests/supervisor/run-supervisor-tests.py` (its case `reports`) runs this project with real
workers. The unit tests of eco-test play the same results without Elm, through the `--fixture`
option of `eco-test/tests/unit/FakeWorker.cpp`, from the copy of them in `FixtureResults.hpp`. Both
check facts in the reports, not their bytes. The script has a list of the tests too, so a change to
a test here must also be made in the script and in `FixtureResults.hpp`.

A native or JVM worker draws other fuzz inputs than a JavaScript one for the same seed. A fuzz test
here must therefore pass on every input or fail on every input.

-}

import Expect
import Fixture
import Fuzz
import Test exposing (Test, describe, fuzz, test, todo)


{-| Thirteen tests, which give six passes, six failures and a todo.
-}
suite : Test
suite =
    describe "Fixture"
        [ test "passes" (\_ -> Expect.equal 4 (Fixture.double 2))
        , test "fails on equality" (\_ -> Expect.equal 5 (Fixture.double 2))
        , test "fails with a message" (\_ -> Expect.fail "a custom \"quoted\" message\non two lines")
        , test "logs then fails" (\_ -> Expect.equal 0 (Debug.log "the value" (Fixture.double 3)))
        , test "logs then passes" (\_ -> Expect.equal 6 (Debug.log "seen" (Fixture.double 3)))
        , todo "write this test"
        , describe "nested"
            [ test "inner passes" (\_ -> Expect.pass)
            , test "inner fails <xml> & 'quotes'" (\_ -> Expect.lessThan 1 (Fixture.double 1))
            , describe "deeper"
                [ test "deepest passes" (\_ -> Expect.notEqual 1 (Fixture.double 1)) ]
            ]
        , fuzz Fuzz.int "fuzz passes" (\n -> Expect.equal (Fixture.double n) (n + n))
        , fuzz (Fuzz.intRange 0 10) "fuzz fails on every input" (\n -> Expect.lessThan 0 n)
        , test "list differs" (\_ -> Expect.equalLists [ 1, 2, 3 ] [ 1, 2, 4 ])
        , test "ünïcödé → label 🎉" (\_ -> Expect.pass)
        ]
