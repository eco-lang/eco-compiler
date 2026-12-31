module C3 exposing (f)

import C2


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 103 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 4)

    else
        C2.f p (n + 3) + 1
