module B3 exposing (f)

import B4


f : Int -> Int
f n =
    B4.f (n + 3)
