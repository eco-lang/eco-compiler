module Mmm exposing (go)

import Hof


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Hof.app (\x -> x * 3) n
