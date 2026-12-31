module B exposing (g)

import C


g : Int -> Int -> ( Int, Int )
g n acc =
    if n > 50 then
        case g (n - 1) (acc * 2) of
            ( a, b ) ->
                ( b, a )

    else
        C.f n (acc + 1)
