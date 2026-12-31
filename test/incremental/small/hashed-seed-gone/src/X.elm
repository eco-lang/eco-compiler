module X exposing (x)

import G
import Hash


x : Int -> ( Int, Int ) -> List (Hash.Hashed G.P)
x n pr =
    if n > 1000 then
        x (n - 1) pr

    else
        [ Hash.hashed (G.g pr n), Hash.hashed (G.g pr (n + 1)) ]
