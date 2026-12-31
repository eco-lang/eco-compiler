module Lib exposing (two)


two : Int -> Int -> Int
two a b =
    if a > 50 then
        two (a - 9) b

    else
        a * 3 + b
