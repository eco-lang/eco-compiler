module D exposing (run)

import B
import T


run : T.T -> Int -> Int
run a n =
    if n == 0 then
        B.differ a a [ a ]

    else
        run a (n - 1) + B.differ a a []
