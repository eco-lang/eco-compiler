module D exposing (f)


f : Int -> Int
f n =
    if n <= 0 then
        4

    else
        f (n - 1) * 4 + n
