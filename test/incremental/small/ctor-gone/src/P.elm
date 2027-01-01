module P exposing (..)

import M


p : Int -> String
p n =
    String.fromInt (M.run (M.Wrap (\a -> a - n)) 5)
