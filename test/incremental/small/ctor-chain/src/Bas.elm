module Bas exposing (go)

import Al
import RunW


go : Int -> String
go n =
    String.fromInt (RunW.run Al.mk n 0)
