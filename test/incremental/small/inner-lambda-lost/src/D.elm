module D exposing (d)

import W


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        d (n - 1) + List.sum (List.map (\w -> W.w (\v -> v + 1) w) (List.range 0 n))
