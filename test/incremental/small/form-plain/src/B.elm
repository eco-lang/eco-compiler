module B exposing (..)


type Inner
    = X Int


count : List (List Inner) -> Int
count xs =
    case xs of
        [] ->
            0

        y :: rest ->
            List.length y + count rest


keep : List (List Inner) -> List (List Inner)
keep xs =
    if List.length xs > 3 then
        keep (List.drop 1 xs)

    else
        List.reverse xs
