module C8 exposing (f)

import C7


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 108 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 9)

    else
        C7.f p (n + 8) + 1
