module M3 exposing (..)

import Dict
import M0
import M1
import M2
import T0


unused : Int
unused =
    0


f0 : Int -> Int
f0 n =
    M1.f9 (\z2 -> M0.f2 z2) (M1.f11 (\z1 -> 3) n)


f1 : (Int -> Int) -> Int -> Int
f1 f n =
    if n <= 1 then
        f n

    else
        f1 f (n - 1) + f (M1.f9 (\z2 -> List.sum (M1.f6 [ n, z2 ])) (M1.f9 (\z1 -> z1) 3))


f3 : Int
f3 =
    List.sum (M1.f6 [ 8 * 3, 8 ])


f8 : (Int -> Int) -> Int -> Int
f8 f n =
    f (List.sum (List.map (\w2 -> f1 f0 w2) (List.range 0 (modBy 4 (f1 M0.f2 n))))) + M1.f7 (List.length (M2.f12 "q" [ "r", String.fromInt n ]))
