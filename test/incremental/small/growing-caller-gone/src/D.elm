module D exposing (f)


f : Int -> a -> b -> Int
f n a b =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ n ] [ a ]


g : Int -> a -> b -> Int
g n a b =
    if n <= -5 then
        1

    else
        2 + f n a b
