module PolymorphicRecursionSwapGrowsTest exposing (main)

{-| The two type variables change places at each call and one of them becomes a list.

No call makes a variable larger than itself, but after two turns `a` is a list of what it was.

-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -
-- CHECK: polymorphic recursion cannot be monomorphized: PolymorphicRecursionSwapGrowsTest.f

import Html exposing (text)


f : Int -> a -> b -> Int
f n a b =
    if n <= 0 then
        0

    else
        1 + g (n - 1) [ b ] a


g : Int -> a -> b -> Int
g n a b =
    f n a b


main =
    let
        _ =
            Debug.log "swap" (f 3 1 2)
    in
    text "done"
