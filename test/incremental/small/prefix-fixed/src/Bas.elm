module Bas exposing (go)

import Lib
import Mid


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Mid.run (Lib.sub n) n 0)
