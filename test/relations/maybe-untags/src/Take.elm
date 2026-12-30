module Take exposing (total)

import T


total : List T.Shape -> Int -> Int
total xs acc =
    case xs of
        [] ->
            acc

        (T.Circle r) :: rest ->
            total rest (acc + String.length r)

        (T.Square a) :: rest ->
            total rest (acc - String.length a)
