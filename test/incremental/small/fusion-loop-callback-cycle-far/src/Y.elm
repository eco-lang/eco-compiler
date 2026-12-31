module Y exposing (k)


k : (Int -> Int) -> Int -> Int
k f n =
    if n > 50 then
        k f (n - 1) + n

    else
        n + 4
