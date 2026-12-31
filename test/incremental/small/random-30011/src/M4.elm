module M4 exposing (..)

import T0


unused : Int
unused =
    0


f13 : Int -> Int -> T0.Box
f13 =
    \x y -> T0.Box y [ x ]
