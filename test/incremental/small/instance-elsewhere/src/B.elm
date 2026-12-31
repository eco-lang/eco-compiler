module B exposing (b, c)


ap : (a -> a) -> a -> a
ap f x =
    f (f x)


b : Int -> String
b n =
    String.fromInt (ap identity n) ++ go identity n


go : (Int -> Int) -> Int -> String
go f n =
    if n > 5 then
        go f (f n - 2)

    else
        String.fromInt (f n)


c : Int -> Int
c n =
    List.sum (List.map negate [ n, 3 ])
