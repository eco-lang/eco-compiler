module C exposing (..)

import B


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        B.len [] n
