module T exposing (T, make, size)


type T
    = K Int Int


make : Int -> T
make n =
    K n n


size : Int -> Int
size n =
    n * 3 + 1
