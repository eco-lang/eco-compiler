module C5 exposing (..)

import C4


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 105 then
        1 + c p (n - 6)

    else
        C4.c p (n + 5) + 1
