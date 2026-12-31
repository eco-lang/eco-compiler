module F2 exposing (f)

import F1
import G


f : ( Int, Int ) -> Int -> G.P
f pr n =
    if n > 502 then
        f pr (n - 8)

    else
        F1.f pr (n + 2)
