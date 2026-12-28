module Aaa exposing (a)


len : List a -> Int -> Int
len xs acc =
    case xs of
        [] ->
            acc

        _ :: rest ->
            len rest (acc + 1)


a : Int -> Int
a n =
    if n <= 0 then
        0

    else
        len [ ( 1, [] ), ( 2, [] ) ] n + a (n - 1)
