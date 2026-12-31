module F exposing (f)

import G


f : ( Int, Int ) -> Int -> G.P
f pr n =
    if n > 500 then
        f pr (n - 7)

    else
        G.g pr n
