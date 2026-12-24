module EmptyDescribeTests exposing (suite)

{-| Checks that eco-test reports a `describe` with no tests in it as elm-test-rs does.
elm-explorations/test makes it one failing test, and the tests beside it still run.
-}

import Expect
import Test exposing (Test, describe, test)


{-| A group of a passing test and an empty group. The failure has the label of the outer group and
not that of the empty one.
-}
suite : Test
suite =
    describe "Has an empty group"
        [ test "fine" (\_ -> Expect.pass)
        , describe "empty" []
        ]
