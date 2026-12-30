module B exposing (x)
import H
x : Int -> List String
x n =
    List.map String.fromInt (H.b 3 (n + 2))
