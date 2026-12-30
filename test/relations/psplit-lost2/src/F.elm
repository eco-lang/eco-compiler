module F exposing (f)


f : ( Int, Int ) -> Int -> ( Int, Int )
f pr k =
    let
        ( a, b ) =
            pr
    in
    if k <= 0 then
        ( b, a )

    else
        ( f3 [ ( b, a * 3 ), ( k, k ) ] (k - 1), a )


f3 : List ( Int, Int ) -> Int -> Int
f3 xs k =
    case xs of
        [] ->
            k

        p :: _ ->
            List.length [ f p (k - 1) ] + k
