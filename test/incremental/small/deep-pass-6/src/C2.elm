module C2 exposing (..)

import C1


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 102 then
        1 + c p (n - 3)

    else
        C1.c p (n + 2) + 1
