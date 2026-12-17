module TodoTests exposing (suite)

import Compat
import Expect
import Test exposing (Test, describe, test, todo)


suite : Test
suite =
    describe "Todo"
        [ test "passes" (\_ -> Expect.equal 6 (Compat.factorial 3))
        , todo "write the factorial of a negative number"
        , describe "nested"
            [ todo "a nested todo"
            , test "nested passes" (\_ -> Expect.pass)
            ]
        ]
