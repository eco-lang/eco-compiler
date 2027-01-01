module B5 exposing (f)

import B6


f : Int -> Int
f n =
    B6.f (n + 5)
