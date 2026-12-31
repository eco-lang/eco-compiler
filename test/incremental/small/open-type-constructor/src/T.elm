module T exposing (..)

type Id a
    = Id Int


mk : Int -> Id a
mk n =
    if n > 100 then
        mk (n - 1)

    else
        Id n


un : Id a -> Int
un i =
    case i of
        Id n ->
            n
