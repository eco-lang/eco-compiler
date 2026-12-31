module B exposing (one)

import D


one : Int -> Int
one n =
    let
        spare m =
            D.f m m
    in
    n + 1
