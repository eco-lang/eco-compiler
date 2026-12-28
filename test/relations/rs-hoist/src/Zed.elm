module Zed exposing (z)


len : List a -> Int -> Int
len xs acc =
    case xs of
        [] ->
            acc

        _ :: rest ->
            len rest (acc + 1)


z : Int -> Int
z n =
    if n <= 0 then
        0

    else
        len [ ( 1, [] ), ( 2, [] ), ( 3, [] ) ] n + z (n - 1)
