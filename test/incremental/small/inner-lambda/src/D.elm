module D exposing (d)


d : Int -> Int
d n =
    if n <= 0 then
        7

    else
        d (n - 1) + List.sum (List.map (\w -> w + 5) (List.range 0 n))
