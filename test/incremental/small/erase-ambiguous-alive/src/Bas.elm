module Bas exposing (go)

import Lib
import RunB


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (RunB.run Lib.size n 0)
