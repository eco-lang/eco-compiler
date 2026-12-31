module C0 exposing (..)


c : ( Int, Int ) -> Int -> Int
c p n =
    if n <= 0 then
        0

    else
        case p of
            ( a, b ) ->
                a - b + c p (n - 1)
