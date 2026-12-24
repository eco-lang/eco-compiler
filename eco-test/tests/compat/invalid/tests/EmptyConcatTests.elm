module EmptyConcatTests exposing (suite)

{-| Checks that eco-test reports a `Test.concat` of no tests as elm-test-rs does.
elm-explorations/test makes it one failing test without a label.
-}

import Test exposing (Test)


{-| The empty `Test.concat`.
-}
suite : Test
suite =
    Test.concat []
