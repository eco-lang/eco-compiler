module C1 exposing (..)

import C0


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 101 then
        case c (n - 2) m of
            ( a, b ) ->
                ( b, a )

    else if n == 51 then
        ( m * 1, n )

    else
        C0.c n (m + 1)
