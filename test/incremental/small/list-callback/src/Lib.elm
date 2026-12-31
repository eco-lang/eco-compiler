module Lib exposing (..)


add : Int -> Int -> Int
add a n =
    if n > 50 then
        add a (n - 1)

    else
        a * 3 + n
