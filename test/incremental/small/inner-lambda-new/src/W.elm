module W exposing (..)


w : (Int -> Int) -> Int -> Int
w f n =
    if n <= 0 then
        f 1

    else
        w f (n - 1) + f n


k : Int
k =
    5
