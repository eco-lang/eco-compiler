module P exposing (..)

import Lib


f : Int -> Int
f x =
    if x > 100 then
        f (x - 1)

    else
        x + 80


g : Int -> Int
g x =
    if x > 100 then
        g (x - 1)

    else
        List.foldl (\p q -> p * q + 3 * p + p * p * 5 + q * 7 + q * 9 + 11 * p) 1 (List.range 1 x)
