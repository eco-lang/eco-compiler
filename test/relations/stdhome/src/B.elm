module B exposing (b)

import G


b : Int -> Int
b n =
    if n > 1000 then
        0

    else
        go n


go : Int -> Int
go n =
    G.tw (\y -> y + 1) (\z -> z * 5 - 2) n + G.tw (\y -> y + 7) (\z -> z * 5 - 2) n
