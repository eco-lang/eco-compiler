module Base exposing (Color(..), choose, dec, inc, later, named, poly, small, twice)

{-| What the other modules read of this one, one kind of thing per definition,
for test/scripts/check-definitions.py.
-}


type Color
    = Red
    | Green Int


inc : Int -> Int
inc n =
    n + 1


dec : Int -> Int
dec n =
    n - 1


twice : (Int -> Int) -> Int -> Int
twice f n =
    f (f n)


choose : (Int -> Int) -> Int -> Int
choose f =
    if f 1 == 2 then
        inc

    else
        dec


poly : Int -> Int
poly x =
    x


{-| Its cost decides whether `Mid.later` is expanded.
-}
small : Int -> (Int -> Int)
small n =
    \m -> m + n


later : Int -> Int -> Int
later a b =
    a * b


named : Color -> Int
named color =
    case color of
        Red ->
            1

        Green n ->
            n
