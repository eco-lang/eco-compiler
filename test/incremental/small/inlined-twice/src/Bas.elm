module Bas exposing (..)

import H


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (H.h n)
