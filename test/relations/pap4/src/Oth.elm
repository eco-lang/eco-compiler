module Oth exposing (go)

import Lib


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Lib.pick n Lib.add n
