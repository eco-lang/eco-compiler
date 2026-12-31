module Mid exposing (go)

import Lo


go : Int -> String
go n =
    String.fromInt (Lo.pick n + 1)
