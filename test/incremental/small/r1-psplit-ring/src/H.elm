module H exposing (h)

import B


h : Int -> String
h n =
    String.fromInt (B.g ( n, n + 1 ) 3 + B.g ( n + 2, 4 ) n)
