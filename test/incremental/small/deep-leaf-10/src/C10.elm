module C10 exposing (..)

import C9


c : Int -> Int -> ( Int, Int )
c n m =
    if n > 110 then
        case c (n - 11) m of
            ( a, b ) ->
                ( b, a )

    else if n == 60 then
        ( m * 10, n )

    else
        C9.c n (m + 10)
