module B exposing (step)


step : Int -> Int
step x =
    if x > 100 then
        step (x - 100)

    else
        x * 3
