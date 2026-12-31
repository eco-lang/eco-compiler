module C exposing (..)

import K


h : Int -> Int
h x =
    K.loop x (\q -> q)
