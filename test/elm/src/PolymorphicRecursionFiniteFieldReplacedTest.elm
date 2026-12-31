module PolymorphicRecursionFiniteFieldReplacedTest exposing (main)

{-| Mutual recursion that puts a record inside a field of itself, which comes to an end.

`f` makes the field `y` an `Int`, whatever it was. `g` puts a record with the other fields into `y`, and that record has no
`y` of its own. So the type of `y` does not grow.

-}

-- CHECK: replaced: 12

import Html exposing (text)


plain : Maybe { r | x : Int } -> Maybe { r | x : Int, y : Int }
plain _ =
    Nothing


wrap : Maybe { r | x : Int, y : Int } -> Maybe { r | x : Int, y : List { r | x : Int } }
wrap _ =
    Nothing


f : Int -> Maybe { r | x : Int } -> Int
f n m =
    if n <= 0 then
        0

    else
        1 + g (n - 1) (plain m)


g : Int -> Maybe { r | x : Int, y : Int } -> Int
g n m =
    f n (wrap m)


main =
    let
        _ =
            Debug.log "replaced" (f 3 (Just { x = 3 }) + f 3 (Just { x = 3, a = 'c' }) + f 3 (Just { x = 3, b = 'c' }) + f 3 (Just { x = 3, c = 'c' }))
    in
    text "done"
