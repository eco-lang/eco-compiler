module Use exposing (go)

import Lib


mk : Int -> Maybe String
mk n =
    if n > 9 then
        mk (n - 1)

    else
        Just (String.fromInt n)


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        Lib.show (mk n)
