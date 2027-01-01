module P exposing (..)

import M


p : Int -> String
p n =
    String.fromInt (M.chooseIf n 4)
