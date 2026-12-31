module PolymorphicRecursionFiniteSwapTest exposing (main)

{-| Mutual recursion in which type variables change places at each call.

`f` is at `Int String` and at `String Int`, and `h` at the three rotations of its three types. The types never grow.

-}

-- CHECK: swap: 5
-- CHECK: rotate: 7

import Html exposing (text)


f : Int -> a -> b -> Int
f n a b =
    if n <= 0 then
        0

    else
        1 + g (n - 1) b a


g : Int -> a -> b -> Int
g n a b =
    f n a b


h : Int -> a -> b -> c -> Int
h n a b c =
    if n <= 0 then
        0

    else
        1 + k (n - 1) b c a


k : Int -> a -> b -> c -> Int
k n a b c =
    h n a b c


main =
    let
        _ =
            Debug.log "swap" (f 5 1 "x")

        _ =
            Debug.log "rotate" (h 7 1 "x" [ 'c' ])
    in
    text "done"
