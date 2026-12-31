module Lo exposing (pick)


pick : Int -> Int
pick n =
    let
        xs : List Int
        xs =
            []
    in
    case ( n, xs ) of
        ( 0, _ ) ->
            1

        ( _, [] ) ->
            n

        ( _, _ :: _ ) ->
            3
