module D exposing (d)

import C10


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        case C10.c n 3 of
            ( a, b ) ->
                d (n - 1) + a - b
