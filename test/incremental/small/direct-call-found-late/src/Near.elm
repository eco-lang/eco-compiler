module Near exposing (run)


run : (Int -> Int -> Int) -> Int -> Int
run f n =
    if n > 100 then
        run f (n - 7)

    else
        f n 1 + 1
