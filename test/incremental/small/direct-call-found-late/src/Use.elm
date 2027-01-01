module Use exposing (start)

import Far
import Near


start : Int -> Int
start n =
    Near.run Far.grow n
