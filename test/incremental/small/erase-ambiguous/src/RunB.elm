module RunB exposing (run)

import Lib


run : (Lib.Box -> Int -> Int) -> Int -> Int -> Int
run f n acc =
    if n <= 0 then
        acc

    else
        f (Lib.Box (String.fromInt n)) n + run f (n - 1) (acc + run f (n - 3) 1)
