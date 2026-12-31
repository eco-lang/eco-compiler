module C4 exposing (..)

import C3


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 104 then
        case c (n - 5) m of
            ( a, b ) ->
                ( b, a )

    else if n == 54 then
        ( m * 4, n )

    else
        C3.c n (m + 4)
