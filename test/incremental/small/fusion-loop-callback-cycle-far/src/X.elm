module X exposing (h)

import Y


h : (Int -> Int) -> Int -> Int
h f n =
    if n > 100 then
        h f (n - 1) + n

    else
        Y.k f n + 3
