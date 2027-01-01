module C exposing (twice)

import B


twice k =
    let
        start =
            B.start
    in
    { start | n = start.n + k }.n
