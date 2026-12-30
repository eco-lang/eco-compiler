module X exposing (x)

import F
import H


x : Int -> List ( Int, Int )
x n =
    [ ( H.h (F.g n 1) n, 1 ), ( H.h (F.g n 2) n, 2 ) ]
