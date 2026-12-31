module M0 exposing (..)

import Dict
import T0


unused : Int
unused =
    0


f0 : List comparable -> Int
f0 xs =
    Dict.size (Dict.fromList (List.map (\x -> ( x, 1 )) xs))


f11 : Int -> Int -> ( Int, Int )
f11 n m =
    if n <= 3 then
        ( String.length (String.repeat (modBy 5 n) "c"), List.sum (List.map (\w1 -> 5) (List.range 0 (modBy 4 n))) )

    else if modBy 3 m == 1 then
        List.foldl (\i62 acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else
        f11 (n - 1) (f0 [ 'c' ])
