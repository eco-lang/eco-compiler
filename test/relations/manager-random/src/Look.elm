module Look exposing (run)


run : Int -> String
run n =
    name (find n 0) n


find : Int -> Int -> Maybe String
find n k =
    if n <= 0 then
        Nothing

    else if n < 100 then
        Just (String.fromInt k)

    else
        find (n - 100) (k + 1)


name : Maybe String -> Int -> String
name m n =
    if n > 100 then
        name m (n - 100)

    else
        case m of
            Just x ->
                x

            Nothing ->
                "none"
