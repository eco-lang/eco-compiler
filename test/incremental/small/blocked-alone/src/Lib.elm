module Lib exposing (mk, start)


start : Int -> Int
start x =
    if x > 1000 then
        start (x - 1)

    else
        x + 2


mk : Int -> (Int -> Int) -> (Int -> Int)
mk n f =
    let
        g =
            \x -> f x + 1
    in
    if n <= 0 then
        g

    else
        mk (n - 1) g
