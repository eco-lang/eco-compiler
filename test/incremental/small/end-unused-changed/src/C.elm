module C exposing (c)

import B


c : Int -> Int
c n =
    if n > 100 then
        c (n - 3)

    else
        B.b n + 1
