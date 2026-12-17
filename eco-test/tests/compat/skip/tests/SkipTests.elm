module SkipTests exposing (suite)

import Compat
import Expect
import Test exposing (Test, describe, skip, test)


suite : Test
suite =
    describe "Skip"
        [ test "runs" (\_ -> Expect.equal 4 (Compat.double 2))
        , skip (test "skipped, would fail" (\_ -> Expect.equal 5 (Compat.double 2)))
        , describe "nested"
            [ skip (describe "a skipped group" [ test "inside" (\_ -> Expect.fail "never run"), test "inside too" (\_ -> Expect.pass) ])
            , test "nested runs" (\_ -> Expect.pass)
            , test "nested fails" (\_ -> Expect.equal 1 (Compat.double 1))
            ]
        ]
