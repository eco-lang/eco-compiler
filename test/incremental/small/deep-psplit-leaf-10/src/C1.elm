module C1 exposing (f)

import C0


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 101 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 2)

    else
        C0.f p (n + 1) + 1
