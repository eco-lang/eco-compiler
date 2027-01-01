module B exposing (b)

import E


b : Int -> String
b n =
    String.fromInt (E.e n)
