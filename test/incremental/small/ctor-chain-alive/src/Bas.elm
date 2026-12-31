module Bas exposing (go)

import Al
import RunW


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (RunW.run Al.mk n 0)
