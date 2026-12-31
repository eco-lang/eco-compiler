module Lib exposing (Box(..), size)


type Box
    = Box String


size : a -> Int -> Int
size a n =
    if n > 50 then
        size a (n - 7)

    else
        n
