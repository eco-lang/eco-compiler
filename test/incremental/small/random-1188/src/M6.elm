module M6 exposing (..)

import Dict
import M0
import M1
import M2
import M3
import M4
import M5
import T0


unused : Int
unused =
    0


f13 : ( Int, Int ) -> Int -> Int
f13 p n =
    if n <= 2 then
        List.length [ p, p ]

    else
        case p of
            ( a, b ) ->
                f13 p (n - 1) + M3.f3
