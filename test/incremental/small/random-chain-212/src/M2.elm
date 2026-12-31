module M2 exposing (..)

import Dict
import M0
import M1
import T0


unused : Int
unused =
    0


f4 : Int -> Int
f4 n =
    if n <= 1 then
        M0.f11
            ( M0.f10 M1.f5 2
            , case M0.f12 n n of
                ( a1, b1 ) ->
                    a1 * 2 - b1
            )
            2

    else
        f4 (n - 1) + List.sum (List.map (\w2 -> 5) (List.range 0 (modBy 4 (M0.f10 M1.f5 n))))


f9 : (Int -> Int) -> Int -> Int
f9 f n =
    f (M0.f10 (\z2 -> M0.f11 ( z2, z2 ) 1) n) + (M0.f11 ( 3, n ) 5 - M0.f10 f4 n)


f13 : (Int -> Int) -> Int -> Int
f13 f n =
    if n <= 2 then
        f n

    else
        f13 f (n - 1) - f (M0.f11 ( f9 (\z1 -> 3) n, M1.f5 1 ) (f9 (\z1 -> 2) 4))


f14 : Int -> Int
f14 n =
    if n <= 2 then
        f4 (String.length (String.repeat (modBy 5 5) "b"))

    else
        f14 (n - 1) + M1.f5 (String.length (String.repeat (modBy 5 4) "a"))
