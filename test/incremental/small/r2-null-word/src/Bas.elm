module Bas exposing (go)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        Lib.small (String.fromInt n)
