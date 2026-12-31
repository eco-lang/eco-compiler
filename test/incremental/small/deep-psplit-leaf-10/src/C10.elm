module C10 exposing (f)

import C9


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 110 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 11)

    else
        C9.f p (n + 10) + 1
