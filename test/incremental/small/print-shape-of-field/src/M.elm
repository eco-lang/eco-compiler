module M exposing (..)

import T


keep : Int -> T.Box -> T.Box
keep n b =
    if n > 100 then
        keep (n - 1) b

    else
        b
