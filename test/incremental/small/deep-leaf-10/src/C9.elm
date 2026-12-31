module C9 exposing (..)

import C8


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 109 then
        case c (n - 10) m of
            ( a, b ) ->
                ( b, a )

    else if n == 59 then
        ( m * 9, n )

    else
        C8.c n (m + 9)
