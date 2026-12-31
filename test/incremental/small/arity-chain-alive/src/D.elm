module D exposing (f)


f : Int -> Int -> Int
f a b =
    if a > 50 then
        f (a - 9) b

    else
        a * 3 + b
