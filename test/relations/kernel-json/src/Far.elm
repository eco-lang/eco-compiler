module Far exposing (go)

import Json.Decode as D

go : Int -> Int -> Int
go n acc =
    if n <= 0 then
        acc

    else
        go (n - 1) (acc + 2)
