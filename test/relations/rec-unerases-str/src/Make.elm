module Make exposing (up)

import Box


up : Int -> Box.Box String -> Box.Box String
up n b =
    if n <= 0 then
        b

    else
        case b of
            Box.Box x ->
                up (n - 1) (Box.Box (x ++ "a"))
