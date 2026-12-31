module L2 exposing (..)

import L1


mk : Int -> Int -> Int
mk n =
    if n > 102 then
        mk (n - 3)

    else
        L1.mk (n + 2)
