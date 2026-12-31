module L exposing (Timer(..), every)


type Timer msg
    = Every Int (Int -> msg)


every : Int -> (Int -> msg) -> Timer msg
every n toMsg =
    Every (List.foldl (\p q -> p * q + 3 * p + p * p * 5 + q * 7 + q * 9 + 11 * p) 1 (List.range 1 n)) toMsg
