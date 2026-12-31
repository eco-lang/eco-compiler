module C3 exposing (..)

import C2


c : ( Int, Int ) -> Int -> Int
c p n =
    if n > 103 then
        1 + c p (n - 4)

    else
        C2.c p (n + 3) + 1
