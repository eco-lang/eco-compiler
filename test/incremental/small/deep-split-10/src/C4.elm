module C4 exposing (..)

import C3


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 104 then
        1 + c p (n - 5)

    else
        C3.c p (n + 4) + 1
