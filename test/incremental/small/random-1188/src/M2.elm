module M2 exposing (..)

import Dict
import M0
import M1
import T0


unused : Int
unused =
    0


f10 : Int -> Int
f10 n =
    M0.f2 (5 * n)


f12 : a -> List a -> List a
f12 a xs =
    List.reverse (a :: xs)
