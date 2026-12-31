module PolymorphicRecursionTwoCirclesTest exposing (main)

{-| Two pairs of functions that call each other at ever larger types.

The message names the same one in each build: the one that has the first definition by name.

-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -
-- CHECK: polymorphic recursion cannot be monomorphized: PolymorphicRecursionTwoCirclesTest.f

import Html exposing (text)


f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        g (n - 1) [ x ] + p (n - 1) x


g : Int -> a -> Int
g n x =
    f n x


p : Int -> a -> Int
p n x =
    if n <= 0 then
        0

    else
        1 + q (n - 1) (Just x)


q : Int -> a -> Int
q n x =
    p n x


main =
    let
        _ =
            Debug.log "circles" (f 3 1 + p 3 'c')
    in
    text "done"
