module Lib exposing (add, inc, pick, sub)


inc : Int -> Int
inc x =
    if x > 100 then
        inc (x - 7)

    else
        x + 1


add : Int -> Int -> Int
add a b =
    if a > 50 then
        add (a - 9) b

    else
        a * 3 + b


fst3 : a -> Int -> Int
fst3 a n =
    if n > 50 then
        fst3 a (n - 9)

    else
        n


sub : Int -> Int -> Int
sub a b =
    if a > 50 then
        sub (a - 9) b

    else
        a * 3 - b


pick : Int -> (Int -> Int -> Int) -> Int -> Int
pick n f m =
    if n > 50 then
        pick (n - 9) f m

    else
        f n m
