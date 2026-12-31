module C1 exposing (..)

import C0


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 101 then
        1 + c p (n - 2)

    else
        C0.c p (n + 1) + 1
