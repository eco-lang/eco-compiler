module C exposing (f)


f : Int -> Int
f n =
    if n <= 0 then
        3

    else
        f (n - 1) * 3 + n
