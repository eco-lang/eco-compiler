module L0 exposing (..)


mk : Int -> Int -> Int
mk n =
    if n > 1000 then
        mk (n - 7)

    else
        \x -> x * n + 1
