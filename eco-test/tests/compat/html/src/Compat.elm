module Compat exposing (double, factorial, Shape(..), area)

{-| Gives the tests of a project in the eco-test compatibility corpus a few small functions to call.

The corpus is a set of small Elm applications, each for one part of what a test runner does.
`eco-test/tests/compat/compare.py` runs them and says what it compares. Each project has its own
copy of this module, whether or not its tests import it.

-}


{-| Returns twice `n`.
-}
double : Int -> Int
double n =
    n * 2


{-| Returns the factorial of `n`, or 1 when `n` is negative.
-}
factorial : Int -> Int
factorial n =
    if n <= 1 then
        1

    else
        n * factorial (n - 1)


{-| A shape given by its size: a circle by its radius, a rectangle by its width and height.
-}
type Shape
    = Circle Float
    | Rect Float Float


{-| Returns the area of a shape, taking pi as 3.
-}
area : Shape -> Float
area shape =
    case shape of
        Circle r ->
            3 * r * r

        Rect w h ->
            w * h
