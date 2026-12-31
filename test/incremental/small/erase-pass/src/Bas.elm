module Bas exposing (..)

import Pass
import T


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.concat (List.map T.un (Pass.pass [ T.mk n ] 3))
