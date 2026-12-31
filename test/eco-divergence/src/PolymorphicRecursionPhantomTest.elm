module PolymorphicRecursionPhantomTest exposing (main)

{-| The type argument that grows is one of which there is no value.

A function is specialized for its type, and `Tag a` and `Tag (List a)` are two types.

-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -
-- CHECK: polymorphic recursion cannot be monomorphized: PolymorphicRecursionPhantomTest.f

import Html exposing (text)


type Tag a
    = Tag


tagOf : a -> Tag a
tagOf _ =
    Tag


retag : Tag a -> Tag (List a)
retag _ =
    Tag


f : Int -> a -> Int
f n x =
    if n <= 0 then
        0

    else
        1 + g (n - 1) (retag (tagOf x))


g : Int -> a -> Int
g n y =
    f n y


main =
    let
        _ =
            Debug.log "phantom" (f 3 1)
    in
    text "done"
