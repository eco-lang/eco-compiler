module K exposing (..)


tr : Int -> Int
tr q =
    if q > 1000 then
        tr (q - 7)

    else
        q * 3


de : Int -> Int
de q =
    if q > 1000 then
        de (q - 9)

    else
        q - 1
