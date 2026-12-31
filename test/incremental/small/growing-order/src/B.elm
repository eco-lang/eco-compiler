module B exposing (one)

import D


one : Int -> Int
one n =
    D.f n n n
