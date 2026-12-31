module D exposing (d)

import G0
import G1
import G2


d : Int -> String
d n =
    if n <= 0 then
        "."

    else
        String.fromInt (n + 1) ++ d (n - 1)
