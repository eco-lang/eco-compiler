module Lib exposing (small, step)


small : Int -> Int
small n =
    step (n + 1)


step : Int -> Int
step n =
    if n > 100 then
        step (n - 9)

    else if n > 50 then
        n * 3

    else
        n * 2
