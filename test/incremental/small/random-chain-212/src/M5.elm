module M5 exposing (..)

import Dict
import M0
import M1
import M2
import M3
import M4
import T0


unused : Int
unused =
    0


f0 : Int -> Int
f0 n =
    if n <= 0 then
        M0.f10 M2.f14 (M1.f5 7)

    else
        f0 (n - 1)
            + ((case M0.f12 n n of
                    ( a1, b1 ) ->
                        a1 * 2 - b1
               )
                - M0.f11 ( 5, n ) 2
              )


f7 : ( Int, Int ) -> Int -> Int
f7 p n =
    if n <= 0 then
        Tuple.first p

    else
        case p of
            ( a, b ) ->
                f7 p (n - 1)
                    + M0.f10 f0
                        (case M1.f3 n b of
                            ( a1, b1 ) ->
                                a1 * 2 - b1
                        )
