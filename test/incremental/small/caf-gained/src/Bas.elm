module Bas exposing (..)

import Lib
import Mid


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Mid.run Lib.f n 0)
