module Hof exposing (results)


compose3 : (a -> b) -> (b -> c) -> (c -> d) -> a -> d
compose3 f g h =
    f >> g >> h


zipWith : (a -> b -> c) -> List a -> List b -> List c
zipWith f xs ys =
    List.map2 f xs ys


fns : List (Float -> Float)
fns =
    [ sqrt, sin, cos, abs ]


pick : Bool -> Int -> Int -> Int
pick b =
    if b then
        (+)

    else
        max


results : Int -> List String
results n =
    [ String.fromInt (List.sum (zipWith (*) [ 1, 2, 3 ] [ n, n, n ]))
    , String.join "|" (zipWith String.repeat [ 1, 2 ] [ "a", "b" ])
    , String.fromInt (round (List.sum (List.map (\f -> f 4) fns)))
    , compose3 String.fromInt String.reverse (String.append "r") (n * 12)
    , String.fromInt (pick (n > 2) n 40)
    ]
