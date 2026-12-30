module Aaa exposing (go)


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        n
