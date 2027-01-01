module Use exposing (all)

import Circle


all : Int -> Int
all n =
    Circle.down n 1 + Circle.down n "a" + Circle.down n [ "b" ] + Circle.down n ( 1, "c" ) + Circle.down n { f = 1 } + Circle.down n (Just 1)
