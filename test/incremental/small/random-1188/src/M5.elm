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


f4 : Int -> Int
f4 n =
    if n <= 2 then
        List.length (M2.f12 "q" [ "r", String.fromInt (List.sum (M2.f12 n [ 3, 4 ])) ])

    else
        f4 (n - 3) + M0.f2 (M0.f2 n)


f5 : (Int -> Int) -> Int -> Int
f5 f n =
    f (List.sum (List.map (\w2 -> M2.f10 w2) (List.range 0 (modBy 4 (M3.f8 (\z1 -> 4) 9))))) + M2.f10 (List.length (M2.f12 ( 1, 8 ) []))
