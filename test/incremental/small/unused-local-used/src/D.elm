module D exposing (f)


f : Int -> a -> Int
f n a =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ a ]


g : Int -> a -> Int
g n a =
    if n <= -5 then
        1

    else
        2 + f n a
