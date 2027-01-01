module N exposing (start)

import M


start : Int -> Int
start n =
    M.apply (\x -> x * n) n
