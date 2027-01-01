module B1 exposing (f)

import B2


f : Int -> Int
f n =
    B2.f (n + 1)
