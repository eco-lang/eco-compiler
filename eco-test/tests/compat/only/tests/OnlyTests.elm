module OnlyTests exposing (suite)

{-| Checks that eco-test runs only the tests marked with `Test.only`, and that its report sets
`autoFail`, which says that the run may not count as passed, as elm-test-rs does. The reason given
in `autoFail` is not compared. The module `Other` holds a test that this module's marks leave out.
-}

import Compat
import Expect
import Test exposing (Test, describe, only, test)


{-| A group with `Test.only` on one test and, a level deeper, on a group of one passing and one
failing test. The two tests without the mark fail if they are run.
-}
suite : Test
suite =
    describe "Only"
        [ test "not run" (\_ -> Expect.fail "not in the only")
        , only (test "only, passes" (\_ -> Expect.equal 4 (Compat.double 2)))
        , describe "nested"
            [ only (describe "only group" [ test "in the group, passes" (\_ -> Expect.pass), test "in the group, fails" (\_ -> Expect.equal 3 (Compat.double 1)) ])
            , test "nested, not run" (\_ -> Expect.fail "not in the only")
            ]
        ]
