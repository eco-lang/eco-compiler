module Lib exposing (..)


inc : Int -> Int
inc x =
    x * 3 + 1


big : Int -> Int -> Int
big a b =
    if a > 50 then
        big (a - 9) b

    else
        a * 3 + b
