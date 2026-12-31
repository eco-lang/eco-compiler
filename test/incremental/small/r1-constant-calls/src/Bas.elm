module Bas exposing (go)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (List.length (List.range Lib.low n) * Lib.low)
