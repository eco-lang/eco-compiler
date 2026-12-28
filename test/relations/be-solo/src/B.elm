module B exposing (x)
import H
x : Int -> List String
x n =
    go n []
go : Int -> List String -> List String
go n acc =
    if n <= 0 then acc
    else go (n - 1) (String.fromInt (H.g n 1) :: acc)
