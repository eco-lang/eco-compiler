module H exposing (h)

import D


h : Int -> String
h n =
    String.fromInt (D.d ( n, n + 1 ) 3 + D.d ( n + 2, 4 ) n)
