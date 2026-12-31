module H exposing (..)

import L8


h0 : (Int -> Int) -> Int
h0 f =
    f 3


h1 : (Int -> Int) -> Int
h1 f =
    h0 f


h : Int -> Int
h n =
    h1 (L8.mk n)
