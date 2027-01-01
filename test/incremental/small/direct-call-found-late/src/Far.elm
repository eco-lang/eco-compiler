module Far exposing (grow)


grow : Int -> Int -> Int
grow n k =
    if n <= 0 then
        k

    else
        grow (n - 1) (k * 3 + n)
