module Bas exposing (go)

import F3


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (F3.c n)
