module PolymorphicRecursionManyShapesTest exposing (main)

{-| `f` and `g` grow: `g` puts its `a` in two lists for `f`, and `f` gives its `b` to `g` as both. `start` leads there with a
function, a list and a record.

One type for the three functions has no end, in several ways at once. The inference of lambda sets must notice that, so that the
compiler gets as far as this message.

-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -
-- CHECK: polymorphic recursion cannot be monomorphized: PolymorphicRecursionManyShapesTest.

import Html exposing (text)


f : Int -> a -> b -> Int
f n a b =
    if n <= 0 then
        0

    else
        1 + g (n - 1) b b


start : Int -> a -> b -> Int
start n a b =
    if n <= 0 then
        0

    else
        1 + f (n - 1) (\_ -> a) [ a ] + f (n - 1) { v = a } a


g : Int -> a -> b -> Int
g n a b =
    if n <= 0 then
        0

    else
        1 + f (n - 1) [ [ a ] ] b + f (n - 1) a [ a ]


main =
    let
        _ =
            Debug.log "sum" (g 2 [ 1 ] [ 1 ] + start 2 1 1 + f 2 1 1)
    in
    text "done"
