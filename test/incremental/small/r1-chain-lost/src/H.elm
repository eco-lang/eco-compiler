module H exposing (h)

import B


h : Int -> String
h n =
    let
        ( a, b ) =
            B.g n 3

        ( c, d ) =
            B.g (n + 1) 4
    in
    String.fromInt (a + b * c - d)
