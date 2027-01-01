module B4 exposing (f)

import B5


f : Int -> Int
f n =
    B5.f (n + 4)
