module Pass exposing (pass)

import T


pass : T.R -> Int -> T.R
pass r n =
    if n > 50 then
        pass r (n - 1)

    else
        r
