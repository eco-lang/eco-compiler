module B exposing (b)

import G


b : Int -> List Int -> List Int
b n xs =
    List.map (\x -> x + n) (G.each go xs)


go : Int -> Int
go x =
    if x > 1000 then
        go (x - 7)

    else
        x * 3 + 1
