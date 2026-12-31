module L3 exposing (..)

import L2


mk : Int -> Int -> Int
mk n =
    if n > 103 then
        mk (n - 4)

    else
        L2.mk (n + 3)
