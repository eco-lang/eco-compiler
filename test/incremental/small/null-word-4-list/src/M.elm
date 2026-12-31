module M exposing (..)

import T4


emp : T4.T -> Int -> Int
emp o n =
    if n > 50 then
        emp o (n - 1)

    else
        case o of
            T4.N ->
                n + 1

            _ ->
                n + 2
