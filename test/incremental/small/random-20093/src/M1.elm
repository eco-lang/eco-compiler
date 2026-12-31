module M1 exposing (..)



unused : Int
unused =
    0


f2 : ( Int, Int ) -> Int -> Int
f2 p n =
    if n <= 3 then
        List.length [ p, p ]

    else
        case p of
            ( a, b ) ->
                (String.length (String.repeat (modBy 5 (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 2))))) "b"))
