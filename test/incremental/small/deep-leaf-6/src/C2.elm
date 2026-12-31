module C2 exposing (..)

import C1


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 102 then
        case c (n - 3) m of
            ( a, b ) ->
                ( b, a )

    else if n == 52 then
        ( m * 2, n )

    else
        C1.c n (m + 2)
