module Use exposing (use)


use : (Int -> Int) -> Int -> Int
use f n =
    if n <= 0 then
        f 1

    else
        use f (n - 1) + f n
