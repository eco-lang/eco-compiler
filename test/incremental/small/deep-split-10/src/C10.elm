module C10 exposing (..)

import C9


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 110 then
        1 + c p (n - 11)

    else
        C9.c p (n + 10) + 1
