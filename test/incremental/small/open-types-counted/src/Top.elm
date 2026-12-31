module Top exposing (top)


top : Int -> ( Int, Bool, Int )
top i =
    ( List.length [], List.isEmpty (List.reverse []), i + 5 )
