module C6 exposing (f)

import C5


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 106 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 7)

    else
        C5.f p (n + 6) + 1
