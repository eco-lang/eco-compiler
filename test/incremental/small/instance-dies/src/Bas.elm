module Bas exposing (..)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Lib.pick n "a" "b" |> String.length)
