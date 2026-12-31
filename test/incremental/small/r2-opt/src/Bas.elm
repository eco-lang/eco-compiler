module Bas exposing (go)

import Pass
import T


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.concat (List.map T.text (Pass.pass [ T.None, T.Some (String.fromInt n) ] n))
