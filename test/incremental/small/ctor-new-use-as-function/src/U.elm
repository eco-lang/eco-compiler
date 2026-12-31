module U exposing (go)

import T


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        T.total (T.mk n)
