module DuplicateTests exposing (suite)

{-| Two tests of one name in a `describe`: elm-explorations/test turns the group into one failing test.
-}

import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Duplicates"
        [ test "same name" (\_ -> Expect.pass)
        , test "same name" (\_ -> Expect.pass)
        , test "other name" (\_ -> Expect.pass)
        ]
