module T exposing (..)


type Id
    = Id Int


type Id2
    = Id2 Int


type Box
    = Box Id Int
    | Other Int Int
    | Empty


mk : Int -> Box
mk n =
    if n > 100 then
        mk (n - 1)

    else
        Box (Id n) n


mk2 : Int -> Id2
mk2 n =
    if n > 100 then
        mk2 (n - 1)

    else
        Id2 n


un2 : Id2 -> Int
un2 i =
    case i of
        Id2 n ->
            n
