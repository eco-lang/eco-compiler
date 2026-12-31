module H exposing (h)

import L


h : Int -> String
h n =
    String.fromInt (n * L.l)
