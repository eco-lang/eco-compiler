module Bas exposing (go)

import Pass
import T
import Use


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Use.use (Pass.pass { kind = T.Green, size = n } n) n)
