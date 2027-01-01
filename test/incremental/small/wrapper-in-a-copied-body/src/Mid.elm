module Mid exposing (twice)

import Lib


twice : Int -> Int
twice n =
    Lib.size n + Lib.size (n + 1)
