module Loop exposing (loop)

import Use


loop : Int -> (Int -> Int) -> Int
loop n f =
    let
        g =
            \x -> f x + 1
    in
    if n <= 0 then
        f 0

    else
        Use.use g n + loop (n - 1) g
