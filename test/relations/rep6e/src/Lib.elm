module Lib exposing (inc, tw)

import Mid


inc : Int -> Int
inc y =
    if y > 1000 then
        inc (y - 1)

    else
        y + 1


tw : (Int -> Int) -> Int -> Int -> Int
tw g k a =
    Mid.run (\x -> g x * 3 + k) a 0
