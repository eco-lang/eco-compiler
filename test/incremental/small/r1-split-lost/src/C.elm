module C exposing (f)


f : ( Int, Int ) -> Int -> Int
f p n =
    if n <= 0 then
        Tuple.first p

    else
        case p of
            ( a, b ) ->
                f p (n - 1) + a * String.length (String.repeat b "x")


keep : List ( Int, Int ) -> Int
keep ps =
    List.length (List.reverse ps)
