module BlankTests exposing (blankDescribe, blankTest)

{-| Checks that eco-test reports a blank test name and a blank `describe` name as elm-test-rs does.
elm-explorations/test puts one failing test in the place of each.
-}

import Expect
import Test exposing (Test, describe, test)


{-| A group whose one test has a name of spaces only. The failing test keeps the group's label.
-}
blankTest : Test
blankTest =
    describe "Blank test name"
        [ test "   " (\_ -> Expect.pass) ]


{-| A group with an empty name. The failing test replaces the whole group, so the test inside it
does not run and the failure has no label.
-}
blankDescribe : Test
blankDescribe =
    describe "" [ test "under a blank group" (\_ -> Expect.pass) ]
