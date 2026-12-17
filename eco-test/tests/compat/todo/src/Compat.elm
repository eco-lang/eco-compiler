module Compat exposing (double, factorial, Shape(..), area)

{-| The code under test in the eco-test compatibility corpus (eco-test/tests/compat/README.md).
-}


double : Int -> Int
double n =
    n * 2


factorial : Int -> Int
factorial n =
    if n <= 1 then
        1

    else
        n * factorial (n - 1)


type Shape
    = Circle Float
    | Rect Float Float


area : Shape -> Float
area shape =
    case shape of
        Circle r ->
            3 * r * r

        Rect w h ->
            w * h
