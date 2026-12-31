module K exposing (..)

import M


loop : Int -> (Int -> Int) -> Int
loop n f =
    if n <= 0 then
        M.run f 0

    else
        let
            k =
                \x -> f x + 1
        in
        1 + M.run k n
