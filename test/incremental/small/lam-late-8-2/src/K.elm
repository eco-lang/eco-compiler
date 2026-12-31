module K exposing (k)

import H


k : Int -> Int
k n =
    if n <= 0 then
        5

    else
        k (n - 1) - H.h n
