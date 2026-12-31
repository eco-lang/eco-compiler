module Mid exposing (run)


run : (Int -> Int -> Int) -> Int -> Int -> Int
run f n acc =
    if n <= 0 then
        acc

    else
        f n acc + run f (n - 1) (acc + run f (n - 3) 1)
