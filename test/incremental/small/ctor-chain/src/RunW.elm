module RunW exposing (run)

import W


run : (Int -> Int -> W.W) -> Int -> Int -> Int
run f n acc =
    if n <= 0 then
        acc

    else
        case f n acc of
            W.W a b ->
                a + b + run f (n - 1) (acc + run f (n - 3) 1)
