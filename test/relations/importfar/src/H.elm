module H exposing (scale)


scale : Int -> Int
scale x =
    if x > 50 then
        scale (x - 50)

    else
        x * 3
