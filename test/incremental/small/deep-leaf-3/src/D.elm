module D exposing (d)

import C3


d : Int -> Int -> ( Int, Int )
d n m =
    if n > 200 then
        case d (n - 1) m of
            ( a, b ) ->
                ( b, a )

    else if n == 77 then
        ( n, 5 )

    else
        C3.c n m
