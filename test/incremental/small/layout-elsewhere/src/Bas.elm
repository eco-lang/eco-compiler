module Bas exposing (go, make)

import T


make : Int -> T.Item
make n =
    if n > 100 then
        make (n - 1)

    else
        T.Item n (n + 1)


go : Int -> String
go n =
    String.fromInt (T.first (make n))
