module C7 exposing (f)

import C6


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 107 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 8)

    else
        C6.f p (n + 7) + 1
