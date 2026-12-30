module Lib exposing (tw)

import Mid


tw : (Int -> Int) -> Int -> Int -> Int
tw g k a =
    Mid.run (\x -> x * 3 + k) (g a) 0
