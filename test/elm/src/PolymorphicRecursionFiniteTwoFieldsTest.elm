module PolymorphicRecursionFiniteTwoFieldsTest exposing (main)

{-| One way back adds the field `y` to a record and the other the field `z`. So there are four sets of fields and no more.
-}

-- CHECK: fields: 7

import Html exposing (text)


withY : Maybe { r | x : Int } -> Maybe { r | x : Int, y : Int }
withY _ =
    Nothing


withZ : Maybe { r | x : Int } -> Maybe { r | x : Int, z : String }
withZ _ =
    Nothing


f : Int -> Maybe { r | x : Int } -> Int
f n r =
    if n <= 0 then
        0

    else
        1 + g (n - 1) (withY r) + g (n - 1) (withZ r)


g : Int -> Maybe { r | x : Int } -> Int
g n r =
    f n r


main =
    let
        _ =
            Debug.log "fields" (f 3 (Just { x = 3 }))
    in
    text "done"
