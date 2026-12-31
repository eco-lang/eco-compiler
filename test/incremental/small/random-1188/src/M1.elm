module M1 exposing (..)

import Dict
import M0
import T0


unused : Int
unused =
    0


f6 : List Int -> List Int
f6 xs =
    List.map (\x -> M0.f2 (List.sum (List.map (\w1 -> w1) (List.range 0 (modBy 4 x))))) (List.reverse xs)


f7 : Int -> Int
f7 n =
    if n <= 1 then
        4

    else
        f7 (n - 3) + List.sum (List.map (\w2 -> M0.f2 w2) (List.range 0 (modBy 4 (M0.f2 n))))


f9 : (Int -> Int) -> Int -> Int
f9 f n =
    if n <= 0 then
        f n

    else
        f9 f (n - 1) - f n


f11 : (Int -> Int) -> Int -> Int
f11 f n =
    if n <= 2 then
        f n

    else
        f11 f (n - 1) + f (f7 (f9 (\z1 -> 6) 1))
