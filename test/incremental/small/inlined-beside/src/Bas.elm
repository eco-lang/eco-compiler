module Bas exposing (go)

import Lib


loop : Int -> Int -> Int
loop n acc =
    if n <= 0 then
        acc

    else
        loop (n - 1) (acc + Lib.inc n)


go : Int -> String
go n =
    String.fromInt (loop n 0 + Lib.big n 3)
