module C exposing (c)

import Dict
import Gd
import Ge


c : Int -> String
c n =
    if n <= 0 then
        "."

    else
        String.fromInt (Gd.total (Dict.fromList [ ( "a", n ) ])) ++ c (n - 1)
