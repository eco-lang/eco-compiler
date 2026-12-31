module L7 exposing (..)

import L6


mk : Int -> Int -> Int
mk n =
    if n > 107 then
        mk (n - 8)

    else
        L6.mk (n + 7)
