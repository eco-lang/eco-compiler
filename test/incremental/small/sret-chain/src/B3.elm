module B3 exposing (..)

import C3


g : Int -> Int -> ( Int, Int )
g a n =
    if n > 50 then
        g a (n - 1)

    else
        C3.f a n
