module K exposing (..)


fix : ((Int -> a) -> Int -> a) -> Int -> a
fix f x =
    if x > 90 then
        fix f (x - 7)

    else
        f (fix f) x
