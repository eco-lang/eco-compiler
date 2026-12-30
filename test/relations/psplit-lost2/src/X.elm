module X exposing (x)

import F


x : Int -> List ( Int, Int )
x n =
    [ F.f ( n, 1 ) 4, F.f ( n, 2 ) 5 ]
