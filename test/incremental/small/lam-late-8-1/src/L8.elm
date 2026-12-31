module L8 exposing (..)

import L7


mk : Int -> Int -> Int
mk n =
    if n > 108 then
        mk (n - 9)

    else
        L7.mk (n + 8)
