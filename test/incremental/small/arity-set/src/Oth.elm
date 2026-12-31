module Oth exposing (go)

import Lib


app : ((Int -> Int) -> Int -> Int) -> Int -> Int
app f n =
    if n > 50 then
        app f (n - 7)

    else
        f (\x -> x + 1) n


go : Int -> String
go n =
    String.fromInt (app (\g k -> g k) n)
