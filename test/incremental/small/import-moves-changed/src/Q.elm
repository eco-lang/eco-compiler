module Q exposing (..)

import Lib


f : Int -> Int
f x =
    if x > 100 then
        f (x - 1)

    else
        x + 81
