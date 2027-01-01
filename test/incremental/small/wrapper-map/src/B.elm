module B exposing (..)


type alias Row =
    { name : String, index : Int, tag : Tag }


{-| A type that only wraps another: a build holds it as the String. -}
type Tag
    = Tag String


rows : Int -> List Row
rows n =
    if n <= 0 then
        []

    else
        { name = String.fromInt n, index = n * 2, tag = Tag "t" } :: rows (n - 1)


names : List Row -> List String
names items =
    List.map .name items


indexes : List Row -> List Int
indexes items =
    List.map .index items
