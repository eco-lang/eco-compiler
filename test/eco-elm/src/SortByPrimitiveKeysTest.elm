module SortByPrimitiveKeysTest exposing (main)

{-| `List.sortBy` and `List.sortWith` over Int, Float and Char elements with
Int, Float and Char keys box nothing (plans/primitive-boxing-elimination.md
step 1). The results are printed as Strings, because a `Debug.log` of a bare
primitive boxes until step 7b. Equal keys keep their order (`by-mod`). NaN keys
are covered by the kernel's unit test (test/kernel/ListSortKernelTest.cpp): the
JS target orders them differently.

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


ints : List Int
ints =
    [ 3, 1, 2, 5, 4 ]


floats : List Float
floats =
    [ 0.5, -1.5, 2.5 ]


chars : List Char
chars =
    [ 'c', 'a', 'z', 'b' ]


showInts : List Int -> String
showInts xs =
    String.join "," (List.map String.fromInt xs)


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
