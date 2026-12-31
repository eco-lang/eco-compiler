module U exposing (use)


use : (Int -> Int) -> Int -> Int
use h n =
    if n <= 0 then
        h n

    else
        use h (n - 1) + h (n * 3)
