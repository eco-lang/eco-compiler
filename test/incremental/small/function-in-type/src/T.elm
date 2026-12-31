module T exposing (..)

type W a
    = W a Int


mk : a -> W a
mk a =
    W a 1


un : W a -> a
un b =
    case b of
        W a _ ->
            a


type alias Any =
    W (Int -> Int)


two : Any -> Any -> Int
two a b =
    un a 1 + un b 2
