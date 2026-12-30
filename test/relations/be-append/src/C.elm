module C exposing (y)
y : Int -> List String
y n =
    go n []
go : Int -> List String -> List String
go n acc =
    if n <= 0 then acc
    else go (n - 1) (String.fromInt (n * 3) :: acc)
