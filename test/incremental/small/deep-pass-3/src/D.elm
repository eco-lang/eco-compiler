module D exposing (d)

import C3


d : ( Int, Int ) -> Int -> Int
d p n =
    if n > 200 then
        1 + d p (n - 1)

    else
        C3.c p n + 5
