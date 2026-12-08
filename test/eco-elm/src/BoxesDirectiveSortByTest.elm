module BoxesDirectiveSortByTest exposing (main)

{-| `List.sortBy` over Int elements (plans/primitive-boxing-elimination.md):
before step 1 the kernel boxed every element to call the key function, which
this test exposed with `-- BOXES: 0` and `-- XFAIL-BOXES:`; step 1 removed the
boxes, and the expected failure with them.

-}

-- BOXES: 0
-- CHECK: sorted: "1,2,3"

import Html exposing (text)


main =
    let
        _ =
            Debug.log "sorted" (String.join "," (List.map String.fromInt (List.sortBy negate [ 1, 3, 2 ] |> List.reverse)))
    in
    text "done"
