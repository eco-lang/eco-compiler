module B exposing (f)


f : Int -> Int
f n =
    if n <= 0 then
        2

    else
        f (n - 1) * 2 + n
