module C0 exposing (..)


c : Int -> Int -> ( Int, Int )
c n m =
    if n <= 0 then
        ( m, n + 1 )

    else
        case c (n - 1) (m + 2) of
            ( a, b ) ->
                ( b, a )


pick : List ( Int, Int ) -> ( Int, Int )
pick xs =
    case xs of
        x :: _ ->
            x

        [] ->
            ( 1, 2 )
