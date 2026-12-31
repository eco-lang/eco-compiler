module L5 exposing (..)

import L4


mk : Int -> Int -> Int
mk n =
    if n > 105 then
        mk (n - 6)

    else
        L4.mk (n + 5)
