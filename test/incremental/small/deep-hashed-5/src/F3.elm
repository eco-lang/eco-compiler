module F3 exposing (f)

import F2
import G


f : ( Int, Int ) -> Int -> G.P
f pr n =
    if n > 503 then
        f pr (n - 9)

    else
        F2.f pr (n + 3)
