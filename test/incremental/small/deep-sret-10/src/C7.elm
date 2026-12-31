module C7 exposing (..)

import C6


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 107 then
        case c (n - 8) m of
            ( a, b ) ->
                ( b, a )

    else if n == 57 then
        ( m * 7, n )

    else
        C6.c n (m + 7)
