module G exposing (f, mk)


f : number -> number
f n =
    if n == 0 then
        1

    else
        f (n - 1) * 2 + n


mk : number -> (Int -> Int)
mk k =
    if k == 0 then
        \x -> x + 1

    else if k == 1 then
        mk (k - 1)

    else
        mk (k - 2)
