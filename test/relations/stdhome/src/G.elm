module G exposing (run, tw)


tw : (Int -> Int) -> (Int -> Int) -> Int -> Int
tw g f n =
    run (\x -> f x * 3 + n) (g n) 0


run : (Int -> Int) -> Int -> Int -> Int
run f n acc =
    if n <= 0 then
        acc

    else
        f n + run f (n - 1) (acc + run f (n - 3) 1)
