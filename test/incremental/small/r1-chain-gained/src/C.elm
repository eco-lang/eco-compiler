module C exposing (f)


f : Int -> Int -> ( Int, Int )
f n acc =
    if n <= 0 then
        pick n (List.map (\i -> ( i, acc )) (List.range n acc))

    else if modBy 3 n == 0 then
        f (n - 1) (acc + 1)

    else
        ( n + String.length (String.repeat n "a"), acc )


pick : Int -> List ( Int, Int ) -> ( Int, Int )
pick n xs =
    case xs of
        x :: _ ->
            x

        [] ->
            ( n, n )
