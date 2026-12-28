module Bas exposing (go)

import Lib


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Lib.tw (\y -> y + 1) n 4
