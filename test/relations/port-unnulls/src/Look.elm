module Look exposing (find, name)


find : Int -> List String -> Maybe String
find n xs =
    case xs of
        [] ->
            Nothing

        x :: rest ->
            if n <= 0 then
                Just x

            else
                find (n - 1) rest


name : Maybe String -> Int -> String
name m n =
    if n > 100 then
        name m (n - 1)

    else
        case m of
            Just s ->
                s

            Nothing ->
                "none"
