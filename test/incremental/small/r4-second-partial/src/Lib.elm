module Lib exposing (tag)


tag : a -> Int -> Int -> Int
tag x a b =
    if a > 50 then
        tag x (a - 9) b

    else
        b - a
