module TodoTests exposing (suite)

{-| Checks that eco-test reports a `Test.todo` as a todo, not as a pass or a failure, as elm-test-rs
does, and still runs the tests beside it.
-}

import Compat
import Expect
import Test exposing (Test, describe, test, todo)


{-| A group with a todo and, a level deeper, a second one. Each stands beside a passing test.
-}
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
