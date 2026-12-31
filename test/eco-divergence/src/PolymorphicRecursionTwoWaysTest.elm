module PolymorphicRecursionTwoWaysTest exposing (main)

{-| `f` comes back to itself at its own type through `g`, and at a larger one through `h`.
-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -
-- CHECK: polymorphic recursion cannot be monomorphized: PolymorphicRecursionTwoWaysTest.f

import Html exposing (text)


f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        g (n - 1) x + h (n - 1) x


g : Int -> a -> Int
g n x =
    f n x


h : Int -> a -> Int
h n x =
    f n [ x ]


main =
    let
        _ =
            Debug.log "ways" (f 3 1)
    in
    text "done"
