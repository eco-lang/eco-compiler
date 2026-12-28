module Bas exposing (go)

import Fns
import Lib


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Lib.tw Fns.call n Fns.all
