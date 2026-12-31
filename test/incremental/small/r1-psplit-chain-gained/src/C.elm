module C exposing (f, keep)


f : ( Int, Int ) -> Int -> Int
f p n =
    if n <= 0 then
        keep [ p, p ]

    else
        case p of
            ( a, b ) ->
                f ( b, a ) (n - 1) + a * String.length (String.repeat b "x")


keep : List ( Int, Int ) -> Int
keep ps =
    List.length (List.reverse ps)
