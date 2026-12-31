module H exposing (h)

import F


h : Int -> String
h n =
    String.fromInt (F.g ( n, n + 1 ) 3 + F.g ( n + 2, 4 ) n)
