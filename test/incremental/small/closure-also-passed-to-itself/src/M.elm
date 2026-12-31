module M exposing (..)


run : (Int -> Int) -> Int -> Int
run f n =
    if n > 30 then
        run f (n - 4)

    else
        f n + f (n + 1) * f (n + 2)
