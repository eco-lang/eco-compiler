module B2 exposing (f)

import B3


f : Int -> Int
f n =
    B3.f (n + 2)
