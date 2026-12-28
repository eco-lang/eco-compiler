module B exposing (b)

import G


b : Int -> List Int -> List Int
b n xs =
    List.map Tuple.first (go n (List.map (\x -> ( x, String.fromInt x )) xs))


go : Int -> List ( Int, a ) -> List ( Int, a )
go n xs =
    if n > 1000 then
        []

    else
        G.each (\( y, t ) -> ( y * n + 1, t )) xs
