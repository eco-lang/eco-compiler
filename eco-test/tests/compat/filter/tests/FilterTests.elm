module FilterTests exposing (suite)

import Compat
import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Filter"
        [ test "apple passes" (\_ -> Expect.equal 4 (Compat.double 2))
        , test "apple fails" (\_ -> Expect.equal 5 (Compat.double 2))
        , test "banana fails" (\_ -> Expect.fail "not selected")
        , describe "apple group"
            [ test "inner" (\_ -> Expect.pass) ]
        , describe "cherry group"
            [ test "inner apple" (\_ -> Expect.pass)
            , test "inner other" (\_ -> Expect.fail "not selected")
            ]
        ]
