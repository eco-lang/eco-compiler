module B exposing (..)

import D
import K


go : (Int -> ( Int, Int )) -> Int -> ( Int, Int )
go rec x =
    if D.un (D.mk x) < 1 then
        D.mk 2

    else
        rec (x // 2)
