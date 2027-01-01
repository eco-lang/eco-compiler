module Use exposing (start)

import Mid


start : Int -> Int
start n =
    if n > 1000 then
        start (n - 7)

    else
        Mid.twice n + 1
