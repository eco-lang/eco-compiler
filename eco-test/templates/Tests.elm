module Tests exposing (suite)

import Expect
import Test exposing (Test, describe, test)


-- See https://package.elm-lang.org/packages/elm-explorations/test/latest to learn more about testing in Elm.
-- Run the tests with `eco test`.


suite : Test
suite =
    describe "A first test suite"
        [ test "addition" <|
            \_ ->
                Expect.equal 10 (3 + 7)
        , test "String.left" <|
            \_ ->
                Expect.equal "a" (String.left 1 "abcdefg")
        ]
