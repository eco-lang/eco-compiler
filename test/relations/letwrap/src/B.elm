module B exposing (b)

import G


b : Int -> List Int -> List Int
b n xs =
    if n > 1000 then
        []

    else
        go n xs


go : Int -> List Int -> List Int
go n xs =
    let
        k =
            n * 3
    in
    List.foldr (\x acc -> (x + k) :: acc) [] (G.each (\y -> y * n + 1) xs)
