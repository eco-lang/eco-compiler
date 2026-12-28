module Far exposing (size)


type alias Fact =
    { n : Int, last : Maybe ( Int, String ) }


size : Int -> Int
size k =
    List.sum (List.map .n (go k []))


go : Int -> List Fact -> List Fact
go k acc =
    if k <= 0 then
        acc

    else
        go (k - 1) ({ n = k, last = Just ( k, "e" ) } :: acc)
