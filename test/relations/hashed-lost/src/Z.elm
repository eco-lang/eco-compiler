module Z exposing (z)

import G


z : Int -> Int
z n =
    if n > 1000 then
        z (n - 3)

    else
        n * 5
