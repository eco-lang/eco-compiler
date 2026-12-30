module Bas exposing (go)

import Lib
import Mid


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Mid.run Lib.intE [ n, 2, 3 ] 4
