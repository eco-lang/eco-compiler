module Lib exposing (..)

wrap : Int -> a -> Maybe a
wrap n a =
    if n > 50 then
        wrap (n - 50) a

    else
        Just a
