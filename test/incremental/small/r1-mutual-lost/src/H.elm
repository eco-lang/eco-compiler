module H exposing (h)

import F


h : Int -> String
h n =
    let
        ( a, b ) =
            F.f n 3

        ( c, d ) =
            F.g (n + 1) 4
    in
    String.fromInt (a + b * c - d)
