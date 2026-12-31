module B exposing (g)

import C


g : ( Int, Int ) -> Int -> Int
g p n =
    if n > 40 then
        g p (n - 7) + String.length (String.repeat n "q")

    else
        C.f p (n + 1) + C.f p (n + 2)
