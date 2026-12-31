module M3 exposing (..)

import M0
import M2
import T0


unused : Int
unused =
    0


f0 : (Int -> Int) -> Int -> Int
f0 f n =
    if n <= 0 then
        f n

    else
        f0 f (n - 1) - f (M0.f1 ( 9, ((\(T0.Box p1 q1) -> p1 + List.length q1) (M2.f4 1 2)) ) ((\(T0.Box p1 q1) -> p1 + List.length q1) (M2.f4 1 6)))
