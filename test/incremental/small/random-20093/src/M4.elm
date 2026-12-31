module M4 exposing (..)

import M1
import M3


unused : Int
unused =
    0


f0 : Int -> Int
f0 n =
    if n <= 2 then
        M3.f4 (String.length (String.repeat (modBy 5 1) "c"))

    else
        f0 (n - 1) + (String.length (String.repeat (modBy 5 (M1.f2 ( 8, n ) n)) "a"))


f5 : Int -> Int
f5 n =
    if n <= 3 then
        M3.f4 (M1.f2 ( 1, n ) 5)

    else
        f5 (n - 1) + (List.sum (List.map (\w2 -> (M1.f2 ( 2, 2 ) n)) (List.range 0 (modBy 4 n))))
