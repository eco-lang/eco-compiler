module B exposing (b)

import G0
import G1
import G2


b : Int -> String
b n =
    if n <= 0 then
        "."

    else
        String.fromInt (G1.g1 [ n, 2 ]) ++ b (n - 1)
