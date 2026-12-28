module H exposing (h)


h : ( Int, Int ) -> Int -> Int
h pr k =
    let
        ( a, b ) =
            pr
    in
    if k <= 0 then
        a * b

    else
        k + h2 [ ( b, a ), ( a, k ) ] (k - 1)


h2 : List ( Int, Int ) -> Int -> Int
h2 xs k =
    case xs of
        [] ->
            k

        p :: rest ->
            h p (k - 1) + h2 rest k
