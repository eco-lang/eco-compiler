module C9 exposing (f)

import C8


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 109 then
        case p of
            ( a, b ) ->
                1 + f ( b, a ) (n - 10)

    else
        C8.f p (n + 9) + 1
