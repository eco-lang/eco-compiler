module Lib exposing (..)


f : Int -> Int
f n =
    if n > 50 then
        f (n - 1)

    else
        n * 7
