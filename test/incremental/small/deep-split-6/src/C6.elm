module C6 exposing (..)

import C5


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 106 then
        1 + c p (n - 7)

    else
        C5.c p (n + 6) + 1
