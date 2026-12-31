module PolymorphicRecursionThroughLocalTest exposing (main)

{-| Local functions that keep their type, call a function of the module at a larger one, and are in the function that it calls.
-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -
-- CHECK: polymorphic recursion cannot be monomorphized: PolymorphicRecursionThroughLocalTest.f

import Html exposing (text)


f : Int -> a -> Int
f k a =
    let
        ev : Int -> b -> Int
        ev n x =
            if n <= 0 then
                0

            else
                od (n - 1) x + g (n - 1) [ x ]

        od : Int -> b -> Int
        od n x =
            if n <= 0 then
                0

            else
                1 + ev (n - 1) x
    in
    ev k a


g : Int -> a -> Int
g n x =
    f n x


main =
    let
        _ =
            Debug.log "local" (f 3 1)
    in
    text "done"
