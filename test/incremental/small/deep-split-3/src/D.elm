module D exposing (d)

import C3


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        d (n - 1) + C3.c ( n, 7 ) 3
