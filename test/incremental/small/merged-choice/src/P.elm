module P exposing (..)

import M


p : Int -> String
p n =
    String.fromInt (List.foldl M.step n [ 3 ])
