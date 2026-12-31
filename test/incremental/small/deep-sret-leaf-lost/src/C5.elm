module C5 exposing (..)

import C4


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 105 then
        case c (n - 6) m of
            ( a, b ) ->
                ( b, a )

    else if n == 55 then
        ( m * 5, n )

    else
        C4.c n (m + 5)
