module Bas exposing (..)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (List.foldr Lib.add 0 (List.range 1 n))
