module C3 exposing (..)


f : ( Int, Int ) -> Int -> Int
f p n =
    if n > 50 then
        f p (n - 1)

    else
        Tuple.first p * Tuple.second p
