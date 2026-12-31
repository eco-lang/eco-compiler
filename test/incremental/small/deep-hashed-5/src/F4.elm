module F4 exposing (f)

import F3
import G


f : ( Int, Int ) -> Int -> G.P
f pr n =
    if n > 504 then
        f pr (n - 10)

    else
        F3.f pr (n + 4)
