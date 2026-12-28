module Bas exposing (go)

import Lib


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Lib.tw Lib.inc n 4
