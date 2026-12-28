module Look exposing (find, look)


find : Int -> Maybe ( Int, String )
find n =
    if n > 1000 then
        find (n - 1000)

    else if n > 3 then
        Just ( n, "x" )

    else
        Nothing


look : Int -> Int -> Int
look n acc =
    if n <= 0 then
        acc

    else
        case find n of
            Just ( a, s ) ->
                look (n - 1) (acc + a + String.length s)

            Nothing ->
                look (n - 1) (acc + 1)
