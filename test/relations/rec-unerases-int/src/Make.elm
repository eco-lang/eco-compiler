module Make exposing (up)

import Box


up : Int -> Box.Box Int -> Box.Box Int
up n b =
    if n <= 0 then
        b

    else
        case b of
            Box.Box x ->
                up (n - 1) (Box.Box (x + n))
