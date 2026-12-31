module W exposing (w)


w : (Int -> Int -> Int) -> Int -> Int
w f n =
    if n <= 0 then
        f 1 2

    else
        w f (n - 1) + f n 3
