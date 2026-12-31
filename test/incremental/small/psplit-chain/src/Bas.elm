module Bas exposing (..)

import B3


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (B3.g ( n, 4 ) 3)
