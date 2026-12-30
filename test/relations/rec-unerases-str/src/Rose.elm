module Rose exposing (size)

import Box


size : Int -> Int -> Int
size n acc =
    if n <= 0 then
        acc

    else
        size (n - 1) (acc + 2)
