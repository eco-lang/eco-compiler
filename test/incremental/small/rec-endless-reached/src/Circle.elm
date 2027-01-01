module Circle exposing (down, plain)

{-| Functions that call each other. `plain` has no type variable and leads back to the others. -}


down : Int -> a -> Int
down n x =
    if n <= 0 then
        0

    else
        pass (n - 1) [ x ] + plain (n - 2)


pass : Int -> a -> Int
pass n x =
    down (n - 1) x


plain : Int -> Int
plain n =
    last (n - 1)


last : Int -> Int
last n =
    down (n - 1) [ n ]
