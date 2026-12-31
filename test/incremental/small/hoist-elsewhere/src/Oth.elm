module Oth exposing (go)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        if Lib.has (n + 1) then
            "one"

        else
            String.fromInt (n * 2)
