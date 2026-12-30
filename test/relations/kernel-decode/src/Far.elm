module Far exposing (go)

import Bytes.Decode as D
import Bytes.Encode as E

go : Int -> Int -> Int
go n acc =
    if n <= 0 then
        acc

    else
        go (n - 1) (acc + 2)
