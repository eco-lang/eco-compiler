module C9 exposing (..)

import C8


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 109 then
        1 + c p (n - 10)

    else
        C8.c p (n + 9) + 1
