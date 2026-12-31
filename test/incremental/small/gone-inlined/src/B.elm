module B exposing (b)

import D


b : Int -> String
b n =
    String.fromInt (D.d n)
