module PolymorphicRecursionNeverRunsTest exposing (main)

{-| The call at the larger type is in a branch that never runs.

A specialization is made for each reference in the code, so the set of them has no end all the same.

-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -
-- CHECK: polymorphic recursion cannot be monomorphized: PolymorphicRecursionNeverRunsTest.f

import Html exposing (text)


f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else if n > n + 1 then
        g n [ x ]

    else
        f (n - 1) x


g : Int -> a -> Int
g n x =
    f n x


main =
    let
        _ =
            Debug.log "never" (f 3 1)
    in
    text "done"
