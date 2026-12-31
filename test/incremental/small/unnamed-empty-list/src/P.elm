module P exposing (..)


type Box a
    = Box a


empty : Maybe (Int -> Int)
empty =
    Nothing


run : Maybe (Int -> Int) -> Int -> Int
run m x =
    case m of
        Nothing ->
            List.foldl (\p q -> p * q + 3 * p + p * p * 5 + q * 7 + q * 9 + 11 * p) 1 (List.range 1 x)

        Just f ->
            f x


keep : List (Int -> Int) -> Int -> Int
keep fs x =
    if List.isEmpty fs then
        List.foldl (\p q -> p * q + 5 * p + p * p * 5 + q * 7 + q * 9 + 11 * p) 2 (List.range 1 x)

    else
        List.length fs
