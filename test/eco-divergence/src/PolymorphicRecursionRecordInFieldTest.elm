module PolymorphicRecursionRecordInFieldTest exposing (main)

{-| Each turn puts a record with the other fields into the field `y`.

A turn that only adds a field comes to an end (`PolymorphicRecursionFiniteRecordFieldsTest`), but here the type of the field grows.

-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -
-- CHECK: polymorphic recursion cannot be monomorphized: PolymorphicRecursionRecordInFieldTest.f

import Html exposing (text)


more : Maybe { r | x : Int } -> Maybe { r | x : Int, y : List { r | x : Int } }
more _ =
    Nothing


f : Int -> Maybe { r | x : Int } -> Int
f n r =
    if n <= 0 then
        0

    else
        1 + g (n - 1) (more r)


g : Int -> Maybe { r | x : Int } -> Int
g n r =
    f n r


main =
    let
        _ =
            Debug.log "fields" (f 3 (Just { x = 3 }))
    in
    text "done"
