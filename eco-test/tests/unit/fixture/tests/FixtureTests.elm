module FixtureTests exposing (suite)

{-| eco-test's report fixture: one test of each kind of result (pass; failures by equality, by message, after a
Debug.log, by comparison, by list diff, by fuzz; a todo; nested describes; labels with XML-special characters and
with non-ASCII text). eco-test-unit's fake worker (tests/unit/FakeWorker.cpp, `--fixture`) plays the same results
without Elm, and tests/supervisor/run-supervisor-tests.py (case `reports`) runs this project with real workers;
both check every report for facts, not bytes. No fuzz test whose input a native or JVM worker would draw
differently (ruling M2): the fuzz tests pass, or fail on every input.
-}

import Expect
import Fixture
import Fuzz
import Test exposing (Test, describe, fuzz, test, todo)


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
