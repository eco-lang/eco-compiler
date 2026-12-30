module Look exposing (run)


run : Int -> String
run n =
    name (find n 0) n


find : Int -> Int -> Maybe { a : String, b : String }
find n k =
    if n <= 0 then
        Nothing

    else if n < 100 then
        Just { a = String.fromInt k, b = "b" }

    else
        find (n - 100) (k + 1)


name : Maybe { a : String, b : String } -> Int -> String
name m n =
    if n > 100 then
        name m (n - 100)

    else
        case m of
            Just x ->
                x.a ++ x.b

            Nothing ->
                "none"
