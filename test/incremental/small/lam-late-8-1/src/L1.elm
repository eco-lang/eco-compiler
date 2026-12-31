module L1 exposing (..)

import L0


mk : Int -> Int -> Int
mk n =
    if n > 101 then
        mk (n - 2)

    else
        L0.mk (n + 1)
