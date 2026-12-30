module H exposing (b)
b : Int -> Int -> List Int
b k n =
    if n <= 0 then [] else (n * k) :: b k (n - 1)
