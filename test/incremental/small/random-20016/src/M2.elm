module M2 exposing (..)

import M1


unused : Int
unused =
    0


f0 : Int -> Int -> ( Int, Int )
f0 n m =
    if n <= 3 then
        ( M1.f2, String.length (String.repeat (modBy 5 1) "b") )

    else if modBy 3 m == 1 then
        List.foldl (\_ acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else
        ( 6, List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 3))) )
