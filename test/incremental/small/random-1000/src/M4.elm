module M4 exposing (..)

import Dict
import M0
import M1
import M2
import M3
import T0


unused : Int
unused =
    0


f3 : Int -> Int -> ( Int, Int )
f3 n m =
    if n <= 2 then
        ( M3.f2 (M3.f2 n), M1.f4 (\z1 -> n) n )

    else if modBy 3 m == 1 then
        ( String.length (String.repeat (modBy 5 (M3.f2 7)) "c"), M0.f0 [ "k", String.fromInt n ] )

    else
        List.foldl (\i42 acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))
