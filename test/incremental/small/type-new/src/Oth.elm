module Oth exposing (go)

import T


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        Debug.toString ( T.size (T.Line n), n )
