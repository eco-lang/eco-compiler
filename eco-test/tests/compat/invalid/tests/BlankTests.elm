module BlankTests exposing (blankDescribe, blankTest)

import Expect
import Test exposing (Test, describe, test)


blankTest : Test
blankTest =
    describe "Blank test name"
        [ test "   " (\_ -> Expect.pass) ]


blankDescribe : Test
blankDescribe =
    describe "" [ test "under a blank group" (\_ -> Expect.pass) ]
