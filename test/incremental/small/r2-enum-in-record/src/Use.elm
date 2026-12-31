module Use exposing (use)

import T


use : T.R -> Int -> Int
use r n =
    if n > 50 then
        use r (n - 1)

    else
        case r.kind of
            T.Red ->
                1

            _ ->
                r.size
