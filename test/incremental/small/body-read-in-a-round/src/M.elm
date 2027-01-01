module M exposing (run)

import B1


run : Int -> Int
run n =
    if n <= 0 then
        0

    else
        run (n - 1) + help n


help : Int -> Int
help n =
    if n <= 0 then
        1

    else
        help (n - 2) + n
