module C0 exposing (f)


f : ( Int, Int ) -> Int -> Int
f p n =
    if n <= 0 then
        Tuple.first p

    else
        case p of
            ( a, b ) ->
                f ( b, a ) (n - 1) + a * String.length (String.repeat b "x")
