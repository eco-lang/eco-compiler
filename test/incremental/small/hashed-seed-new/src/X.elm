module X exposing (x)

import G
import Hash


x : Int -> ( Int, Int ) -> List (Hash.Hashed G.P)
x n pr =
    if n > 1000 then
        x (n - 1) pr

    else
        let
            p =
                G.g pr n
        in
        List.map Hash.hashed (List.reverse [ p, p ])
