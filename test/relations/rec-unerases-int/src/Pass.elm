module Pass exposing (pick)

import Box


pick : Int -> Box.Box Int -> Box.Box Int -> Box.Box Int
pick n a b =
    if n > 0 then
        pick (n - 1) b a

    else
        a
