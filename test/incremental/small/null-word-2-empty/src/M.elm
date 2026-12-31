module M exposing (..)

import T2


emp : T2.T -> Int -> Int
emp o n =
    if n > 50 then
        emp o (n - 1)

    else
        case o of
            T2.N ->
                n + 1

            _ ->
                n + 2
