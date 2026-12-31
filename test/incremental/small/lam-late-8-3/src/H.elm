module H exposing (..)

import L8


h0 : (Int -> Int) -> Int
h0 f =
    f 3


h1 : (Int -> Int) -> Int
h1 f =
    h0 f


h2 : (Int -> Int) -> Int
h2 f =
    h1 f


h : Int -> Int
h n =
    h2 (L8.mk n)
