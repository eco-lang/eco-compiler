module BoxesDirectiveSortByTest exposing (main)

{-| `List.sortBy` over `Int`s sorts correctly and boxes no element to call the key function.

The key function `negate` takes a raw `Int`, and the kernel must pass each element to it as one. The
`BOXES` line fails if any `Int` is boxed. It is checked where the test runner counts boxes; the
other runners check only the sorted list.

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
