module B exposing (x)
x : Int -> List String
x n =
    go n [] ++ go (n + 1) [ "b" ]
go : Int -> List String -> List String
go n acc =
    if n <= 0 then acc
    else go (n - 1) (String.fromInt (n) :: acc)
