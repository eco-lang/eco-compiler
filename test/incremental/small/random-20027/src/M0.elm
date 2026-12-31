module M0 exposing (..)



unused : Int
unused =
    0


f1 : ( Int, Int ) -> Int -> Int
f1 p n =
    if n <= 3 then
        Tuple.first p

    else
        case p of
            ( a, b ) ->
                f1 p (n - 1) + (String.length (String.repeat (modBy 5 b) "c"))


f6 : Int -> Int
f6 n =
    if n <= 1 then
        f1 ( (List.sum (List.map (\w1 -> 4) (List.range 0 (modBy 4 5)))), (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 n)))) ) (String.length (String.repeat (modBy 5 n) "c"))

    else
        f6 (n - 3) + (f1 ( (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 9)))), (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 4)))) ) (4 * 1))
