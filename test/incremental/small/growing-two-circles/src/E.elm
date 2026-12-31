module E exposing (three)


three : Int -> Int
three n =
    p n n


p : Int -> a -> Int
p n x =
    if n <= 0 then
        0

    else
        1 + q (n - 1) x


q : Int -> a -> Int
q n x =
    if n <= -5 then
        1

    else
        2 + p n x
