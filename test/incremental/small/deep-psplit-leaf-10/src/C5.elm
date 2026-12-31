module C5 exposing (f)

import C4


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 105 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 6)

    else
        C4.f p (n + 5) + 1
