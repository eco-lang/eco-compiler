module Cyc exposing (AA(..), BB(..), build, depth)


type AA
    = NA
    | CA BB


type BB
    = NB
    | CB AA


build : Int -> AA
build n =
    if n <= 0 then
        NA

    else
        CA (CB (build (n - 1)))


depth : AA -> Int -> Int
depth a acc =
    case a of
        NA ->
            acc

        CA NB ->
            acc

        CA (CB r) ->
            depth r (acc + 1)
