module CallbackWithUnusedCaptureInNestedFoldTest exposing (main)

{-| Checks a callback of a fold inside the callback of another fold, where the inner one reads an outer variable only in a definition
that nothing uses.

The optimizer removes the definition, and the callback goes on capturing the variable. The outer fold's loop, a function of its own in the
output, has to have it too.

-}

-- CHECK: unused: 11
-- CHECK: in tuple: 10

import Html


unused : List Int -> List (List Int) -> Int
unused b items =
    List.foldl
        (\c acc ->
            List.foldr
                (\v1 v2 ->
                    let
                        v3 =
                            b
                    in
                    v2 + v1
                )
                acc
                c
        )
        3
        items


inTuple : List Int -> List (List Int) -> Int
inTuple b items =
    List.foldl
        (\c acc ->
            List.foldr
                (\v1 v2 ->
                    case
                        ( v1
                        , let
                            v3 =
                                b
                          in
                          "0"
                        )
                    of
                        ( 3, v3 ) ->
                            v2 * 2

                        v3 ->
                            v2 + Tuple.first v3
                )
                acc
                c
        )
        1
        items


main : Html.Html msg
main =
    let
        _ =
            Debug.log "unused" (unused [ 1 ] [ [ 1, 2 ], [ 5 ] ])

        _ =
            Debug.log "in tuple" (inTuple [ 1 ] [ [ 1, 2, 3 ], [ 5 ] ])
    in
    Html.text ""
