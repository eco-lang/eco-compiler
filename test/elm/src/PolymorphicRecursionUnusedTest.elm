module PolymorphicRecursionUnusedTest exposing (main)

{-| `f` and `g` call each other at ever larger types, but nothing uses them.

Only definitions that the program reaches are specialized, so the program compiles.

-}

-- CHECK: used: 2

import Html exposing (text)


f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ x ]


g : Int -> a -> Int
g n x =
    f n x


used : Int -> Int
used n =
    n + 1


main =
    let
        _ =
            Debug.log "used" (used 1)
    in
    text "done"
