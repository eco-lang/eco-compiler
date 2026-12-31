module D exposing (d)

import C6


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        case C6.c n 3 of
            ( a, b ) ->
                d (n - 1) + a - b
