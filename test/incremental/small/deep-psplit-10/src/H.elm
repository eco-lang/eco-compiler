module H exposing (h)

import C10


h : Int -> String
h n =
    String.fromInt (C10.f ( n, n + 1 ) 3 + C10.f ( n + 2, 4 ) n)
