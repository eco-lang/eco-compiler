module Pass exposing (..)

import T


pass : List T.Box -> Int -> List T.Box
pass xs n =
    if n > 50 then
        pass xs (n - 1)

    else
        xs
