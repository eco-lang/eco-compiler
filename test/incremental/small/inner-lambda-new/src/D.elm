module D exposing (d)

import W


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        d (n - 1) + List.sum (List.map (\w -> w + W.k) (List.range 0 n))
