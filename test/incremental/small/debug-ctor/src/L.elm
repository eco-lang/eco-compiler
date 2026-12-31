module L exposing (..)

import Debug


tell : String -> a -> a
tell =
    Debug.log


show : a -> String
show =
    Debug.toString


twice : (a -> a) -> a -> a
twice f =
    f << f
