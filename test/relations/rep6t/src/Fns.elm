module Fns exposing (all, call)


all : List (Int -> Int)
all =
    [ \x -> x + 1 ]


call : (Int -> Int) -> Int
call f =
    if f 1 > 100 then
        call (\x -> f x)

    else
        f 2
