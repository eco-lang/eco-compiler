module H exposing (..)

import L2


h0 : (Int -> Int) -> Int
h0 f =
    f 3


h : Int -> Int
h n =
    h0 (L2.mk n)
