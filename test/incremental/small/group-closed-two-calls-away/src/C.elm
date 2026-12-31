module C exposing (..)

import M


h : Int -> Int
h x =
    M.g x * 2 + M.g 7
