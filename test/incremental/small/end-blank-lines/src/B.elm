module B exposing (b)


b : Int -> Int
b n =
    if n > 100 then
        b (n - 1)

    else
        n * 2


spare : Int -> Int
spare n =
    n + 9
