module Pass exposing (..)

import T


pick : Int -> T.Id a -> T.Id a -> T.Id a
pick n x y =
    if n > 50 then
        pick (n - 1) y x

    else
        x
