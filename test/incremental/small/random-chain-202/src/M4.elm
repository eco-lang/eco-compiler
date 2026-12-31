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


f6 : Int -> Int
f6 n =
    if n <= 0 then
        String.length (String.repeat (modBy 5 M1.f11) "a")

    else
        f6 (n - 1) + M3.f13 ( M3.f0 M3.f12 7, 1 ) (M3.f13 ( n, 9 ) n)


f9 : List Int -> List Int
f9 xs =
    List.map
        (\x ->
            M3.f13
                ( M0.f3 (\z1 -> 5) 4
                , case M3.f8 x 9 of
                    ( a1, b1 ) ->
                        a1 * 2 - b1
                )
                (9 * 1)
        )
        (List.reverse xs)
