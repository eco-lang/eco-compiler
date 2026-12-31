module M4 exposing (..)

import M1
import M2


unused : Int
unused =
    0


f1 : Int -> Int -> ( Int, Int )
f1 n m =
    if n <= 2 then
        ( (\( a2, b2 ) -> a2 * 2 - b2) (M2.f0 (n - m) (String.length (String.repeat (modBy 5 m) "c"))), n * m )

    else if modBy 3 m == 1 then
        M2.f0 M1.f2 ((\( a1, b1 ) -> a1 * 2 - b1) (M2.f0 9 m))

    else
        f1 (n - 1) ((\( a1, b1 ) -> a1 * 2 - b1) (M2.f0 m 1))


f4 : (Int -> Int) -> Int -> Int
f4 f n =
    if n <= 2 then
        f n

    else
        f4 f (n - 1) - f (String.length (String.repeat (modBy 5 (4 + n)) "b"))
