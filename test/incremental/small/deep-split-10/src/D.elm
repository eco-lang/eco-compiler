module D exposing (d)

import C10


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        d (n - 1) + C10.c ( n, 7 ) 3
