module Bas exposing (go)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        if Lib.has n then
            "yes"

        else
            String.fromInt n
