module D exposing (d)


d : Int -> List Int -> List Int
d n xs =
    if n > 100 then
        d (n - 1) xs

    else
        let
            ys =
                List.map (\x -> x + n) xs
        in
        ys
