module H exposing (h)

import C6


h : Int -> String
h n =
    String.fromInt (C6.f ( n, n + 1 ) 3 + C6.f ( n + 2, 4 ) n)
