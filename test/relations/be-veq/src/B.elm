module B exposing (x)
type alias R = { a : Int, b : Maybe String }
x : Int -> List String
x n =
    if mk n == mk (n + 1) then [ "eq" ] else [ "ne" ]
mk : Int -> R
mk n = if n > 100 then { a = n, b = Nothing } else { a = 3, b = Just (String.fromInt n) }
