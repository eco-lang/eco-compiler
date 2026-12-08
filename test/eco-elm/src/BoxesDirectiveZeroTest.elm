module BoxesDirectiveZeroTest exposing (main)

{-| The `-- BOXES:` directive's zero case (plans/primitive-boxing-elimination.md
step 0): Int, Float and Char arithmetic, a record of them and a list of Ints,
none of which needs a boxed primitive. The program logs only Strings, because a
`Debug.log` of a bare primitive boxes it until step 7b.

-}

-- BOXES: 0
-- CHECK: sum: "55"
-- CHECK: record: "3.5 c"
-- CHECK: list: "2,4,6"

import Html exposing (text)


type alias Point =
    { x : Int, y : Float, c : Char }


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
