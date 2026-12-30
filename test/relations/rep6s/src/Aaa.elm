module Aaa exposing (go)


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        n


pick : Int -> Int -> Int
pick n =
    if n > 7 then
        \x -> x + n

    else
        \x -> x * n
