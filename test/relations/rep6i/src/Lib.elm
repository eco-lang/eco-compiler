module Lib exposing (tw)

import Mid


tw : Int -> Int -> Int
tw k a =
    Mid.run (\x -> x * 3 + k) a 0
