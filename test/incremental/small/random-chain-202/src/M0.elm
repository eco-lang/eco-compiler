module M0 exposing (..)

import Dict
import T0


unused : Int
unused =
    0


f3 : (Int -> Int) -> Int -> Int
f3 f n =
    f (List.sum (List.map (\w1 -> w1) (List.range 0 (modBy 4 n))) + (n + n)) + (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 9))) - 2)
