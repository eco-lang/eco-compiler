module D exposing (d)

import C6


d : ( Int, Int ) -> Int -> Int
d p n =
    if n > 200 then
        case p of
            ( a, b ) ->
                1 + d ( b, a ) (n - 1)

    else
        C6.f p n + 5
