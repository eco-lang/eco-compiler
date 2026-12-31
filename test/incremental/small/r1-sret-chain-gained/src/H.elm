module H exposing (h)

import B


h : Int -> String
h n =
    case B.g n 3 of
        ( a, b ) ->
            String.fromInt (a - b)
