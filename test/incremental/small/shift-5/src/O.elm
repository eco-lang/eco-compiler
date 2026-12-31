module O exposing (o)

import P5
import W


o : Int -> Int
o n =
    if n <= 0 then
        3

    else
        P5.sumBy (\q -> q * 7 + n) [ n - 1, n - 2 ] + W.w (\x a -> a + x * 11) 2
