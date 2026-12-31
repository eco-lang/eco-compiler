module F5 exposing (f)

import F4
import G


f : ( Int, Int ) -> Int -> G.P
f pr n =
    if n > 505 then
        f pr (n - 11)

    else
        F4.f pr (n + 5)
