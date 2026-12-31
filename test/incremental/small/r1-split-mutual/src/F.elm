module F exposing (f, g)


f : ( Int, Int ) -> Int -> Int
f p n =
    if n <= 0 then
        Tuple.first p

    else
        case p of
            ( a, b ) ->
                f ( b, a ) (n - 1) + a * String.length (String.repeat b "x")


g : ( Int, Int ) -> Int -> Int
g p n =
    if n > 40 then
        case p of
            ( a, b ) ->
                g ( b, a + 1 ) (n - 7) + String.length (String.repeat n "q")

    else
        f p (n + 1) + f p (n + 2)
