module PassingTests exposing (arithmetic, suite)

{-| Checks that eco-test reports passing unit tests as elm-test-rs does: at the top of a group, in
nested groups, and in more than one exposed value and module (`Second` is the other module).
-}

import Compat exposing (Shape(..))
import Expect
import Test exposing (Test, describe, test)


{-| Five passing tests, at three depths of `describe`.
-}
suite : Test
suite =
    describe "Passing"
        [ test "double" (\_ -> Expect.equal 8 (Compat.double 4))
        , describe "nested"
            [ test "factorial 5" (\_ -> Expect.equal 120 (Compat.factorial 5))
            , describe "deeper"
                [ test "area of a rectangle" (\_ -> Expect.within (Expect.Absolute 1.0e-9) 6 (Compat.area (Rect 2 3)))
                , test "strings" (\_ -> Expect.equal "ab" (String.append "a" "b"))
                ]
            ]
        , test "lists" (\_ -> Expect.equalLists [ 1, 2, 3 ] (List.map Compat.double [ 0, 1, 2 ] |> List.map (\n -> n // 2 + 1)))
        ]


{-| A second exposed value, one passing test outside any group.
-}
arithmetic : Test
arithmetic =
    test "a second exposed test" (\_ -> Expect.atLeast 0 (Compat.factorial 3))
