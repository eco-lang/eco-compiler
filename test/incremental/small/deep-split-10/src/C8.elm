module C8 exposing (..)

import C7


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 108 then
        1 + c p (n - 9)

    else
        C7.c p (n + 8) + 1
