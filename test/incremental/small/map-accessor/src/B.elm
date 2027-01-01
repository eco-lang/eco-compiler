module B exposing (..)


type alias Row =
    { name : String, index : Int }


rows : Int -> List Row
rows n =
    if n <= 0 then
        []

    else
        { name = String.fromInt n, index = n * 2 } :: rows (n - 1)


names : List Row -> List String
names items =
    List.map .name items


indexes : List Row -> List Int
indexes items =
    List.map .index items
