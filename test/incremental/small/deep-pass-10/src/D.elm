module D exposing (d)

import C10


d : ( Int, Int ) -> Int -> Int
d p n =
    if n > 200 then
        1 + d p (n - 1)

    else
        C10.c p n + 5
