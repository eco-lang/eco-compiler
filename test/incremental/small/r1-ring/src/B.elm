module B exposing (g)

import C


g : Int -> Int -> ( Int, Int )
g n acc =
    if n > 50 then
        g (n - 1) (acc * 2)

    else if modBy 5 n == 0 then
        C.f n acc

    else
        C.f (n + String.length (String.repeat acc "b")) (acc + 1)
