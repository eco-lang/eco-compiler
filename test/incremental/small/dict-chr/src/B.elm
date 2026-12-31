module B exposing (b)

import Dict
import Gd
import Ge


b : Int -> String
b n =
    if n <= 0 then
        "."

    else
        String.fromInt (Ge.tot (Dict.fromList [ ( n, 2 ) ])) ++ b (n - 1)
