module DuplicateTests exposing (suite)

{-| Checks that eco-test reports two tests of one name in a `describe` as elm-test-rs does.
elm-explorations/test turns the group into one failing test.
-}

import Expect
import Test exposing (Test, describe, test)


{-| A group of three passing tests, two of them with the same name. None of the three runs, not even
the one whose name is unique.
-}
suite : Test
suite =
    describe "Duplicates"
        [ test "same name" (\_ -> Expect.pass)
        , test "same name" (\_ -> Expect.pass)
        , test "other name" (\_ -> Expect.pass)
        ]
