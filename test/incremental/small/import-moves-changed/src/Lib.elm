module Lib exposing (..)

apply : (Int -> Int) -> (Int -> Int) -> Int -> Int
apply f g n =
    if n < 1 then
        n

    else
        f (g (apply f g (n - 1)))
