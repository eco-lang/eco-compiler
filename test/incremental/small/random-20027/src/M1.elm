module M1 exposing (..)

import M0


unused : Int
unused =
    0


f2 : Int -> Int
f2 n =
    if n <= 1 then
        n

    else
        f2 (n - 2) + (M0.f6 (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 n)))))


f3 : List Int -> List Int
f3 xs =
    List.map (\x -> List.sum (List.map (\w2 -> (M0.f6 w2)) (List.range 0 (modBy 4 (M0.f1 ( 3, 1 ) 9))))) (List.reverse xs)
