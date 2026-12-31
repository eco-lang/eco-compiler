module Bas exposing (go)

import Lib
import Mid


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Mid.run (Lib.tag n 2) n 0)
