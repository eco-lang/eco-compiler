module BoxesDirectiveZeroTest exposing (main)

{-| A program that needs no boxed primitive allocates none.

It adds `Int`s in a loop, reads an `Int`, a `Float` and a `Char` from a record, and doubles the
`Int`s of a list, and the `BOXES` line bounds the boxes at zero. The program logs only
Strings, so the count does not depend on how `Debug.log` treats a bare primitive.

-}

-- BOXES: 0
-- CHECK: sum: "55"
-- CHECK: record: "3.5 c"
-- CHECK: list: "2,4,6"

import Html exposing (text)


{-| A record with one field of each primitive type that is stored raw.
-}
type alias Point =
    { x : Int, y : Float, c : Char }


{-| Returns `acc` plus the sum of 1 to `n`.
-}
sumTo : Int -> Int -> Int
sumTo acc n =
    if n <= 0 then
        acc

    else
        sumTo (acc + n) (n - 1)


main =
    let
        p =
            { x = 1, y = 2.5, c = 'c' }

        _ =
            Debug.log "sum" (String.fromInt (sumTo 0 10))

        _ =
            Debug.log "record" (String.fromFloat (toFloat p.x + p.y) ++ " " ++ String.fromChar p.c)

        _ =
            Debug.log "list" (String.join "," (List.map (\n -> String.fromInt (n * 2)) [ 1, 2, 3 ]))
    in
    text "done"
