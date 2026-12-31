module C4 exposing (f)

import C3


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 104 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 5)

    else
        C3.f p (n + 4) + 1
