module T exposing (Item(..), first)


type Item
    = Item Int Int


first : Item -> Int
first item =
    case item of
        Item a _ ->
            a
