module M2 exposing (..)

import M0
import M1
import T0


unused : Int
unused =
    0


f4 : Int -> Int -> T0.Box
f4 n m =
    if n > 100 then
        f4 (n - 7) m

    else if m > 5 then
        T0.Box (M0.f1 ( (M0.f1 ( m, m ) 4), (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 6)))) ) (M1.f2 m)) [ m ]

    else
        T0.Box (List.sum (M1.f3 [ m, n ])) [ n, String.length (String.repeat (modBy 5 7) "b") ]


f5 : Int -> Int
f5 n =
    if n <= 3 then
        List.sum (List.map (\w2 -> (M0.f1 ( 5, 5 ) 9)) (List.range 0 (modBy 4 (List.sum (List.map (\w1 -> 7) (List.range 0 (modBy 4 8)))))))

    else
        f5 (n - 3) + (M1.f2 (M0.f6 n))
