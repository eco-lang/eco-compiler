module M exposing (..)


apply : (Int -> Int) -> Int -> Int
apply f n =
    f n + List.sum (List.map (\w -> n) (List.range 0 3))


swap : Int -> Int -> ( Int, Int )
swap =
    \x y -> ( y, x )


step : Int -> Int
step =
    max 3


run : Int -> Int
run n =
    apply step n
