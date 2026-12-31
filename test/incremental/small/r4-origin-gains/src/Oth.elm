module Oth exposing (go)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Lib.tag n 1 4)
