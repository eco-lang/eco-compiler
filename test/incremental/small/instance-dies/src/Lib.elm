module Lib exposing (..)


pick : Int -> a -> a -> a
pick n a b =
    if n > 50 then
        pick (n - 1) a b

    else
        a
