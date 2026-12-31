module C6 exposing (..)

import C5


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 106 then
        case c (n - 7) m of
            ( a, b ) ->
                ( b, a )

    else if n == 56 then
        ( m * 6, n )

    else
        C5.c n (m + 6)
