module F exposing (f, g)


f : Int -> Int -> ( Int, Int )
f n acc =
    if n <= 0 then
        pick n (List.map (\i -> ( i, acc )) (List.range n acc))

    else if modBy 3 n == 0 then
        g (n - 1) (acc + String.length (String.repeat n "a"))

    else
        g (n - 2) (acc + String.length (String.repeat n "c"))


g : Int -> Int -> ( Int, Int )
g n acc =
    if n <= 5 then
        f (n - 1) (acc + String.length (String.repeat n "d"))

    else
        f (n - 3) (acc + String.length (String.repeat n "e"))


pick : Int -> List ( Int, Int ) -> ( Int, Int )
pick n xs =
    case xs of
        x :: _ ->
            x

        [] ->
            ( n, n )
