module M exposing (..)

import Array exposing (Array)


sumTo : Int -> Int
sumTo n =
    if n <= 0 then
        0

    else
        n + sumTo (n - 1)


chooseIf : Int -> Int -> Int
chooseIf =
    if sumTo 10 > 20 then
        \a b -> a * b

    else
        \a b -> a - b


step : Int -> Int -> Int
step =
    if sumTo 3 > 20 then
        \a b -> a * b

    else
        \a b -> a - b


big : Int -> Array Int
big n =
    Array.initialize (n + 40) (\i -> i) |> Array.set 5 n |> Array.push 3


m : Int -> String
m n =
    String.fromInt (Array.foldl step 0 (big n) + Array.foldr step n (Array.map (\x -> x + 1) (big 2)) + List.foldl step 0 [ 1, 2 ])
