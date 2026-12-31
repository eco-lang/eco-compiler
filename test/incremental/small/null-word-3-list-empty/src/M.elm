module M exposing (..)

import T3


emp : T3.T -> Int -> Int
emp o n =
    if n > 50 then
        emp o (n - 1)

    else
        case o of
            T3.N ->
                n + 1

            _ ->
                n + 2
