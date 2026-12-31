module PolymorphicRecursionFiniteRecordFieldsTest exposing (main)

{-| Mutual recursion in which each turn adds the field `y` to the other fields of a record.

A record has one field `y`, so the second turn adds nothing: there are two types of `f` for each of the two records.

-}

-- CHECK: fields: 6
-- CHECK: more: 6

import Html exposing (text)


more : Maybe { r | x : Int } -> Maybe { r | x : Int, y : Int }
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
            Debug.log "fields" (f 6 (Just { x = 3 }))

        _ =
            Debug.log "more" (f 6 (Just { x = 3, z = 'c' }))
    in
    text "done"
