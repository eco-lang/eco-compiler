module SkipTests exposing (suite)

{-| Checks that eco-test leaves out the tests marked with `Test.skip`, runs the ones beside them,
and sets `autoFail` in its report, which says that the run may not count as passed, as elm-test-rs
does. The reason given in `autoFail` is not compared.
-}

import Compat
import Expect
import Test exposing (Test, describe, skip, test)


{-| A group with `Test.skip` on one test and, a level deeper, on a group of two. Of the three tests
that run, the last one fails.
-}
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
