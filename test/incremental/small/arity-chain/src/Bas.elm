module Bas exposing (go)

import C1


go : Int -> String
go n =
    let
        g x =
            C1.f x
    in
    String.fromInt (g n 2 + List.sum (List.map (C1.f n) [ 1, 2 ]))
