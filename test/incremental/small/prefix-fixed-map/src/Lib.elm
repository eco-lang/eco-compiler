module Lib exposing (sub)


sub : Int -> Int -> Int
sub a b =
    if a > 50 then
        sub (a - 9) b

    else
        b - 3
