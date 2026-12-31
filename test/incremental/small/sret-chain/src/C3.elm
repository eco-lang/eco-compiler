module C3 exposing (..)


f : Int -> Int -> ( Int, Int )
f a n =
    if n > 50 then
        f a (n - 1)

    else
        ( a, n )
