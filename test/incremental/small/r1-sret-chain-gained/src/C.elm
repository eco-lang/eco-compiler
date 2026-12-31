module C exposing (f, pick)


f : Int -> Int -> ( Int, Int )
f n acc =
    if n <= 0 then
        pick (List.reverse [ ( acc, n ), ( n, acc ) ])

    else
        case f (n - 1) (acc + 2) of
            ( a, b ) ->
                ( b, a )


pick : List ( Int, Int ) -> ( Int, Int )
pick xs =
    case xs of
        x :: _ ->
            x

        [] ->
            ( 1, 2 )
