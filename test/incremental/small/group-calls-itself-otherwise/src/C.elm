module C exposing (..)

import K
import M


h : Int -> Int
h x =
    M.g K.tr x + 2
