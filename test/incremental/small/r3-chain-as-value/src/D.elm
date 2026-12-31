module D exposing (d)

import F1


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        d (n - 1) + n
