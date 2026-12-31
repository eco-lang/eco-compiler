module M exposing (..)

import T1


emp : T1.T -> Int -> Int
emp o n =
    if n > 50 then
        emp o (n - 1)

    else
        case o of
            T1.N ->
                n + 1

            _ ->
                n + 2
