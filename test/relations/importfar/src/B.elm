module B exposing (step)

import H


step : Int -> Int
step x =
    if x > 100 then
        step (x - 100)

    else
        H.scale x
