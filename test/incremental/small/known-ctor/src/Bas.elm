module Bas exposing (..)

import K
import T


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        T.show K.zero
