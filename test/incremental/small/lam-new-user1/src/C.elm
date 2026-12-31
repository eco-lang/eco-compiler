module C exposing (c)

import G0
import G1
import G2


c : Int -> String
c n =
    if n <= 0 then
        "."

    else
        String.fromInt (G2.g2 [ n, 3 ] + G2.g2 [ n ]) ++ c (n - 1)
