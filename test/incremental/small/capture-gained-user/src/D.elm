module D exposing (d)

import W


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        d (n - 1) + W.w (\x -> x + 5) n
