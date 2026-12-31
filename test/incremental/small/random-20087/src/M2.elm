module M2 exposing (..)

import M0


unused : Int
unused =
    0


f7 : (Int -> Int) -> Int -> Int
f7 f n =
    f 4 + (M0.f9 ( (M0.f9 ( 7, n ) n), ((\( a1, b1 ) -> a1 * 2 - b1) (M0.f0 8 n)) ) ((\( a1, b1 ) -> a1 * 2 - b1) (M0.f0 7 n)))
