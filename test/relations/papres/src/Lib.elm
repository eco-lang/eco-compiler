module Lib exposing (step)


step : (Int -> Int) -> Int -> Int -> Int
step f k n =
    if n <= 0 then
        k

    else
        f n + step f k (n - 1) * step f k (n - 3)
