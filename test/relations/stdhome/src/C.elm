module C exposing (c)

import G


c : Int -> Int
c n =
    if n > 1000 then
        0

    else
        G.tw (\y -> y - 4) (\z -> z + n) n + G.run (\y -> y * 2) n 1
