module X exposing (x)

import F5
import G
import Hash


x : Int -> ( Int, Int ) -> Int
x n pr =
    if n > 1000 then
        x (n - 1) pr

    else
        List.sum (List.map total (ps n pr))


ps : Int -> ( Int, Int ) -> List G.P
ps n pr =
    [ F5.f pr n, F5.f pr (n + 1) ]


total : G.P -> Int
total (G.P a bs) =
    a + List.sum bs
