module PolymorphicRecursionFiniteCallerOrderTurnedTest exposing (main)

{-| Mutual recursion that needs three types of `f` and two of `g`, with two callers, of which `two` comes first.

The types are `Int Int`, `(List Int) (List Int)` and `(List Int) (List (List Int))`. `two` asks for all three itself, and
with `one` alone each leads to the next. The program compiles whichever caller comes first; the
other order is `PolymorphicRecursionFiniteCallerOrderTest`.

-}

-- CHECK: callers: 36

import Html exposing (text)


one : Int -> Int
one n =
    f n n n


two : Int -> Int
two n =
    f n n n + f n [ n ] [ n ] + f n [ n ] [ [ n ] ]


f : Int -> a -> b -> Int
f n a b =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ n ] [ a ]


g : Int -> a -> b -> Int
g n a b =
    if n <= -5 then
        1

    else
        2 + f n a b


main =
    let
        _ =
            Debug.log "callers" (two 3 + one 3)
    in
    text "done"
