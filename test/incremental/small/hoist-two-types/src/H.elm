module H exposing (f, g)


type Steps
    = Steps (List (Maybe (Int -> Int))) Int
    | Done


f : Int -> Int
f n =
    apply n (steps n)


g : Int -> Int
g n =
    case more n of
        Steps list m ->
            apply m list

        Done ->
            n


steps : Int -> List (Maybe (Int -> Int))
steps n =
    if n > 3 then
        [ Nothing, Nothing ]

    else
        [ Just (\x -> x + n), Nothing, Just (\x -> x - n) ]


more : Int -> Steps
more n =
    if n > 5 then
        Steps [ Nothing, Nothing ] n

    else if n > 2 then
        Steps [ Just (\x -> x * n) ] 2

    else
        Done


apply : Int -> List (Maybe (Int -> Int)) -> Int
apply n list =
    List.foldl
        (\maybe acc ->
            case maybe of
                Just h ->
                    h acc

                Nothing ->
                    acc + 1
        )
        n
        list
