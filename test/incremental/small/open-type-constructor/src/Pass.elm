module Pass exposing (..)

import T


pick : Int -> T.Id a -> T.Id a -> T.Id a
pick n a b =
    if n > 5 then
        pick (n - 5) b a

    else
        a
