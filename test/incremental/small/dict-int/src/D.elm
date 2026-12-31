module D exposing (d)

import Dict
import Gd
import Ge


d : Int -> String
d n =
    if n <= 0 then
        "."

    else
        String.fromInt (n + 1) ++ d (n - 1)
