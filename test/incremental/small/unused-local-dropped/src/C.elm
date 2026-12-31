module C exposing (two)

import D


two : Int -> Int
two n =
    let
        spare m =
            D.f m [ m ]
    in
    n + spare n
