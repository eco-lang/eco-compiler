module X exposing (h)


h : (Int -> Int) -> Int -> Int
h f n =
    if n > 100 then
        h f (n - 1) + n

    else
        n + 3
