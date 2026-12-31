module L6 exposing (..)

import L5


mk : Int -> Int -> Int
mk n =
    if n > 106 then
        mk (n - 7)

    else
        L5.mk (n + 6)
