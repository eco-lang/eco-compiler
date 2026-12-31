module C3 exposing (..)

import C2


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 103 then
        case c (n - 4) m of
            ( a, b ) ->
                ( b, a )

    else if n == 53 then
        ( m * 3, n )

    else
        C2.c n (m + 3)
