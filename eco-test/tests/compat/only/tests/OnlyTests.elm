module OnlyTests exposing (suite)

import Compat
import Expect
import Test exposing (Test, describe, only, test)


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
