module M exposing (..)


apply : (Int -> Int) -> Int -> Int
apply f n =
    f n + List.sum (List.map (\w -> n) (List.range 0 3))


step : Int -> Int
step =
    max 3


run : Int -> Int
run n =
    if n <= 0 then
        0

    else
        run (n - 1) + apply step n
