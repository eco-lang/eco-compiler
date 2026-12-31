module W exposing (W(..), mk)


type W
    = W Int Int


mk : Int -> Int -> W
mk =
    W
