module CaseOnBuiltValueLayoutsTest exposing (main)

{-| A `case` on a value built just above it, whose branches read constructors with fields of
different kinds.

`Speed` holds a `Float`, `Size` two `Int`s and `Name` a `String` and an `Int`. The value's fields
are results of calls, so the compiler does not pick the branch itself, and the branches for the other
constructors stay in the program. They read the value as if it had their fields, and never run.

-}

-- CHECK: size: 42
-- CHECK: speed: 5
-- CHECK: name: 8

import Html exposing (text)


type Fact
    = Speed Float
    | Size Int Int
    | Name String Int


count : List Int -> Int
count xs =
    List.foldl (\x n -> n + x * x) 0 xs


main =
    let
        size =
            Size (count [ 1, 1, 2 ]) (count [ 1, 1, 1, 2 ])

        _ =
            Debug.log "size" <|
                case size of
                    Speed v ->
                        round (v * 2.5)

                    Size w h ->
                        w * h

                    Name s n ->
                        String.length s + n

        speed =
            Speed (toFloat (count [ 1, 1 ]))

        _ =
            Debug.log "speed" <|
                case speed of
                    Speed v ->
                        round (v * 2.5)

                    Size w h ->
                        w * h

                    Name s n ->
                        String.length s + n

        name =
            Name (String.fromInt (count [ 3, 4 ])) (count [ 1, 1, 2 ])

        _ =
            Debug.log "name" <|
                case name of
                    Speed v ->
                        round (v * 2.5)

                    Size w h ->
                        w * h

                    Name s n ->
                        String.length s + n
    in
    text "done"
