module F exposing (f, g)


f : ( Int, Int ) -> Int -> ( Int, Int )
f pr k =
    let
        ( a, b ) =
            pr
    in
    if k <= 0 then
        ( b, a )

    else
        f2 [ ( b, a * 3 ), ( k, k ) ] (k - 1)


f2 : List ( Int, Int ) -> Int -> ( Int, Int )
f2 xs k =
    case xs of
        [] ->
            ( k, k )

        p :: _ ->
            f p (k - 1)


g : Int -> Int -> ( Int, Int )
g a b =
    if a <= 0 then
        ( b, a )

    else
        g (a - 1) (b * 3 + a)
