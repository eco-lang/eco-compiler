module L4 exposing (..)

import L3


mk : Int -> Int -> Int
mk n =
    if n > 104 then
        mk (n - 5)

    else
        L3.mk (n + 4)
