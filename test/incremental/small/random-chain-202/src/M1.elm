module M1 exposing (..)

import Dict
import M0
import T0


unused : Int
unused =
    0


f1 : Int -> Int
f1 n =
    if n <= 2 then
        M0.f3 (\z2 -> M0.f3 (\z1 -> 9) n) 3

    else
        f1 (n - 3) + n


f7 : ( Int, Int ) -> Int -> Int
f7 p n =
    if n <= 0 then
        Tuple.second p

    else
        case p of
            ( a, b ) ->
                f7 p (n - 1) + (String.length (String.repeat (modBy 5 n) "b") + List.sum (List.map (\w1 -> w1) (List.range 0 (modBy 4 b))))


f11 : Int
f11 =
    1919
