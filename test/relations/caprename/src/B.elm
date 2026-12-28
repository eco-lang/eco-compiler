module B exposing (b)

import G


b : Int -> List Int -> List Int
b n xs =
    if n > 1000 then
        []

    else
        go (\q -> q + n) (\r -> r * n) xs


go : (Int -> Int) -> (Int -> Int) -> List Int -> List Int
go fun gun xs =
    List.concatMap (\i -> if i > 90 then [] else G.each (\y -> fun y + gun y) xs) xs
