module V exposing (go)

import G
import U


go : Int -> Int
go n =
    if n <= 0 then
        U.use G.f 3

    else
        go (n - 1) + 1
