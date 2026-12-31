module C8 exposing (..)

import C7


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 108 then
        case c (n - 9) m of
            ( a, b ) ->
                ( b, a )

    else if n == 58 then
        ( m * 8, n )

    else
        C7.c n (m + 8)
