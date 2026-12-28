module Lib exposing (intE, tag)


put : List Int -> Int -> Int
put e acc =
    if List.length e > 100 then
        put (List.drop 1 e) acc

    else
        acc * 7 + List.sum e


intE : Int -> Int -> Int
intE n =
    put [ n, n + 1 ]


tag : Int -> Int -> Int
tag n =
    put [ n ]
