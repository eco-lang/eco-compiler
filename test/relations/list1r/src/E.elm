module E exposing (f)


f : Int -> Int
f n =
    if n <= 0 then
        5

    else
        f (n - 1) * 5 + n
