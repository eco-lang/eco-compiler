module C2 exposing (f)

import C1


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 102 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 3)

    else
        C1.f p (n + 2) + 1
