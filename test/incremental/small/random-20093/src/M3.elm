module M3 exposing (..)

import M1


unused : Int
unused =
    0


f3 : Int -> Int
f3 n =
    M1.f2 ( (n + 6), (M1.f2 ( 7, 5 ) n) ) (String.length (String.repeat (modBy 5 2) "c"))


f4 : Int -> Int
f4 n =
    if n <= 1 then
        M1.f2 ( (4 + 7), (5 - n) ) n

    else
        f4 (n - 3) + (List.sum (List.map (\w2 -> (M1.f2 ( w2, w2 ) w2)) (List.range 0 (modBy 4 9))))
