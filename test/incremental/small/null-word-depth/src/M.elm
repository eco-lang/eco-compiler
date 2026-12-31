module M exposing (empty)

import Outer exposing (Outer(..))


empty : Outer -> Int -> Int
empty o n =
    if n > 50 then
        empty o (n - 1)

    else
        case o of
            ONone ->
                n + 1

            _ ->
                n + 2
