module Lib exposing (..)

twice : (Int -> Int -> Int) -> Int -> Int
twice f n =
    f n n
