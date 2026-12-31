module Bas exposing (go)

import Inner
import M
import Outer exposing (Outer(..))


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.concat
            [ String.fromInt (M.empty ONone n)
            , String.fromInt (M.empty (OSome Inner.INone) n)
            , Inner.text (Inner.ISome (String.fromInt n))
            ]
