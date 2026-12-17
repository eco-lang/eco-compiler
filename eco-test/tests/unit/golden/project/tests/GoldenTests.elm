module GoldenTests exposing (suite)

{-| eco-test's golden project (eco-test/tests/unit/golden/README.md): one test of each kind of result, so that
every reporter's per-result text, summary and framing is recorded from elm-test-rs and compared with eco-test's.
No fuzz test whose input a native or JVM worker would draw differently (ruling M2): the fuzz tests pass, or fail
on every input.
-}

import Expect
import Fuzz
import Golden
import Test exposing (Test, describe, fuzz, test, todo)


suite : Test
suite =
    describe "Golden"
        [ test "passes" (\_ -> Expect.equal 4 (Golden.double 2))
        , test "fails on equality" (\_ -> Expect.equal 5 (Golden.double 2))
        , test "fails with a message" (\_ -> Expect.fail "a custom \"quoted\" message\non two lines")
        , test "logs then fails" (\_ -> Expect.equal 0 (Debug.log "the value" (Golden.double 3)))
        , test "logs then passes" (\_ -> Expect.equal 6 (Debug.log "seen" (Golden.double 3)))
        , todo "write this test"
        , describe "nested"
            [ test "inner passes" (\_ -> Expect.pass)
            , test "inner fails <xml> & 'quotes'" (\_ -> Expect.lessThan 1 (Golden.double 1))
            , describe "deeper"
                [ test "deepest passes" (\_ -> Expect.notEqual 1 (Golden.double 1)) ]
            ]
        , fuzz Fuzz.int "fuzz passes" (\n -> Expect.equal (Golden.double n) (n + n))
        , fuzz (Fuzz.intRange 0 10) "fuzz fails on every input" (\n -> Expect.lessThan 0 n)
        , test "list differs" (\_ -> Expect.equalLists [ 1, 2, 3 ] [ 1, 2, 4 ])
        , test "ünïcödé → label 🎉" (\_ -> Expect.pass)
        ]
