module B exposing (..)


keep : Int -> Int
keep n =
    if n > 100 then
        keep (n - 1)

    else
        n


len : List (Int -> Int) -> Int -> Int
len xs k =
    k + 7
