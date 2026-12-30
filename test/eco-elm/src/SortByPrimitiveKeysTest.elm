module SortByPrimitiveKeysTest exposing (main)

{-| `List.sortBy` and `List.sortWith` on Int, Float and Char elements pass elements and keys raw. A
sort that boxed them would still give the right order, so the order alone would not show it.

The `BOXES` line allows the program no boxed Int, Float or Char. The results are logged as Strings,
and the CHECK lines give the order of each. In `by-mod`, elements with equal keys keep their order.
NaN keys are left out because the JS target orders them differently;
`test/kernel/ListSortKernelTest.cpp` tests one with the native kernel.

-}

-- BOXES: 0
-- CHECK: int-by-negate: "5,4,3,2,1"
-- CHECK: by-mod: "3,6,9,1,4,7,2,5,8"
-- CHECK: float-by-negate: "2.5,0.5,-1.5"
-- CHECK: float-by-floor: "-1.5,0.5,2.5"
-- CHECK: char-by-identity: "abcz"
-- CHECK: char-by-code: "abcz"
-- CHECK: int-by-char: "2,0,1"
-- CHECK: with-desc: "9,7,4,2"
-- CHECK: with-float: "-1.5,0.5,2.5"
-- CHECK: with-char: "zcba"

import Html exposing (text)


{-| Five distinct Ints, out of order.
-}
ints : List Int
ints =
    [ 3, 1, 2, 5, 4 ]


{-| Three Floats, out of order, one of them negative.
-}
floats : List Float
floats =
    [ 0.5, -1.5, 2.5 ]


{-| Four distinct Chars, out of order.
-}
chars : List Char
chars =
    [ 'c', 'a', 'z', 'b' ]


{-| Returns the Ints in decimal, separated by commas.
-}
showInts : List Int -> String
showInts xs =
    String.join "," (List.map String.fromInt xs)


{-| Returns the Floats as `String.fromFloat` writes them, separated by commas.
-}
showFloats : List Float -> String
showFloats xs =
    String.join "," (List.map String.fromFloat xs)


main =
    let
        _ =
            Debug.log "int-by-negate" (showInts (List.sortBy negate ints))

        _ =
            Debug.log "by-mod" (showInts (List.sortBy (modBy 3) (List.range 1 9)))

        _ =
            Debug.log "float-by-negate" (showFloats (List.sortBy negate floats))

        _ =
            Debug.log "float-by-floor" (showFloats (List.sortBy floor floats))

        _ =
            Debug.log "char-by-identity" (String.fromList (List.sortBy identity chars))

        _ =
            Debug.log "char-by-code" (String.fromList (List.sortBy Char.toCode chars))

        _ =
            Debug.log "int-by-char" (showInts (List.sortBy (\i -> Maybe.withDefault 'z' (List.head (List.drop i [ 'y', 'z', 'x' ]))) [ 0, 1, 2 ]))

        _ =
            Debug.log "with-desc" (showInts (List.sortWith (\a b -> compare b a) [ 2, 9, 4, 7 ]))

        _ =
            Debug.log "with-float" (showFloats (List.sortWith compare floats))

        _ =
            Debug.log "with-char" (String.fromList (List.sortWith (\a b -> compare b a) chars))
    in
    text "done"
