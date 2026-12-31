module Bas exposing (go)

import Lib
import RunB


go : Int -> String
go n =
    String.fromInt (RunB.run Lib.size n 0)
