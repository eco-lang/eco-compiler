module Bas exposing (..)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (List.sum (List.map (Lib.sub n) (List.range 1 n)))
