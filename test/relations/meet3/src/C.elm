module C exposing (c)


find : Int -> List ( Int, a ) -> Maybe a
find k xs =
    case xs of
        [] ->
            Nothing

        ( j, v ) :: rest ->
            if j == k then
                Just v

            else
                find k rest


c : Int -> String
c n =
    case find n [ ( 1, "a" ), ( 2, "b" ) ] of
        Just s ->
            s

        Nothing ->
            "?"
