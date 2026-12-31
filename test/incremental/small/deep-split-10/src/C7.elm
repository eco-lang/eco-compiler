module C7 exposing (..)

import C6


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 107 then
        1 + c p (n - 8)

    else
        C6.c p (n + 7) + 1
