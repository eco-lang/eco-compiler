module B exposing (one)


one : Int -> Int
one n =
    let
        ev : Int -> a -> Int
        ev m x =
            if m <= 0 then
                0

            else
                1 + od (m - 1) x

        od : Int -> a -> Int
        od m x =
            if m <= -5 then
                1

            else
                2 + ev m x
    in
    ev n n + ev n [ n ]
