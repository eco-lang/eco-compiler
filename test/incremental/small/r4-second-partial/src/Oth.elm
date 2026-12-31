module Oth exposing (go)



go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (n + 4)
