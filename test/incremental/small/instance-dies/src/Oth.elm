module Oth exposing (..)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Lib.pick n 1 2)
