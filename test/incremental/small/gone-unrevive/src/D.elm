module D exposing (d)

import E


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        d (n - 1) + List.sum (List.map E.e (List.reverse [ n, 2 ]))
