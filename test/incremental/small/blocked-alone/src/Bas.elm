module Bas exposing (go)

import Lib
import Use


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Use.use (Lib.mk 3 Lib.start) n)
