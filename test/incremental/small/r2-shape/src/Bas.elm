module Bas exposing (go)

import Pass
import T
import Use


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Use.use (Pass.pass [ Just T.Dot, Nothing, Just (T.Line n 3) ] n))
