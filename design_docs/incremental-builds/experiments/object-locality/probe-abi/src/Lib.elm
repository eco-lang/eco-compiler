module Lib exposing (runAll, sumAll, applyAll, sumMap, other1, other2)


applyAll : (Int -> Int) -> List Int -> List Int
applyAll f xs =
    case xs of
        [] ->
            []

        x :: rest ->
            f x :: applyAll f rest


sumMap : (Int -> Int) -> List Int -> Int
sumMap f xs =
    case xs of
        [] ->
            0

        x :: rest ->
            f x + sumMap f rest


runAll : Int -> List Int -> List Int
runAll n xs =
    applyAll (\x -> x * n + 77) xs


sumAll : Int -> List Int -> Int
sumAll n xs =
    sumMap (\x -> x * n + 77) xs


other1 : Int -> Int
other1 n =
    n * 3 + 1


other2 : List Int -> Int
other2 xs =
    List.sum xs

