module C exposing (two)

import D


two : Int -> Int
two n =
    D.f n n n + D.f n [ n ] [ n ] + D.f n [ n ] [ [ n ] ]
