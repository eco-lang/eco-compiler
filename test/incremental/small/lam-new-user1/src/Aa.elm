module Aa exposing (a)

import G0
import G1
import G2


a : Int -> String
a n =
    if n <= 0 then
        "."

    else
        String.fromInt (n + 5) ++ a (n - 1)
