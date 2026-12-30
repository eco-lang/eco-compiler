module B exposing (x)
x : Int -> List String
x n =
    List.map (\f -> f 5) [ k n, k (n + 1) ] |> List.map (\g -> g 6) |> List.map String.fromInt
k : Int -> Int -> Int -> Int
k a b c = if a <= 0 then b * c else k (a - 1) (b + c) (c + 1)
