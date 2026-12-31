module Bas exposing (..)

import B3


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        let
            ( p, q ) =
                B3.g n 3
        in
        String.fromInt (p * q)
