module D exposing (d)

import C3


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        case C3.c n 3 of
            ( a, b ) ->
                d (n - 1) + a - b
