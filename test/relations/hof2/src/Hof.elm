module Hof exposing (app)


app : (Int -> Int) -> Int -> Int
app f n =
    if n <= 0 then
        0

    else
        f n + app f (n - 1) * app f (n - 3)
