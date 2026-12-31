module Look exposing (go)


find : Int -> Maybe String
find n =
    if n > 3 then
        Just (String.fromInt n)

    else if n > 100 then
        find (n - 1)

    else
        Nothing


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        case find n of
            Just s ->
                s

            Nothing ->
                "-"
