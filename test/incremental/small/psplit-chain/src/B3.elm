module B3 exposing (..)

import C3


g : ( Int, Int ) -> Int -> Int
g p n =
    if n > 50 then
        g p (n - 1)

    else
        C3.f p n
