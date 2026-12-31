module C exposing (..)

import B
import K


h : Int -> ( Int, Int )
h =
    K.fix B.go
