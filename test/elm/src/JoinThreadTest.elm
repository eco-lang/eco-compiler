module JoinThreadTest exposing (main)

{-| A value built in the branches of an `if` and matched right after it need not be allocated: where
it can, the compiler passes the tag and the fields out of the branches instead
(`EcoFoldProject.cpp`). A branch without a field then supplies a placeholder for it. These programs
check the results, which would be wrong if a `case` read a placeholder or another branch's field.
They do not check that nothing is allocated.

  - `maybeInt`: a `Maybe` with an `Int` payload.
  - `maybeString`: a `Maybe` with a `String` payload, which is a boxed field.
  - `area`: a type of three constructors, one of them without fields, chosen by a chain of `if`s.
  - `resultMix`: a `Result` whose constructors hold fields of different types at one index,
    `Ok Int` and `Err String`. The pass must not take such a field from the wrong branch, and leaves
    the value as it is. `Circle Float` and `Rect Int Int` in `area` differ in the same way.

-}

-- CHECK: maybeInt: 590
-- CHECK: shape: 1148
-- CHECK: result: 125
-- CHECK: maybeString: 35


{-| Three constructors with different fields: a `Float`, two `Int`s, and none.
-}
type Shape
    = Circle Float
    | Rect Int Int
    | NoShape


{-| Folds over 1 to `n`: adds `2 * i`, or subtracts 1 where 3 divides `i`.
-}
maybeInt : Int -> Int
maybeInt n =
    List.foldl
        (\i acc ->
            case
                if modBy 3 i == 0 then
                    Nothing

                else
                    Just (i * 2)
            of
                Just v ->
                    acc + v

                Nothing ->
                    acc - 1
        )
        0
        (List.range 1 n)


{-| Builds a `Shape` chosen by `i` modulo 3 and returns a number computed from its fields.
-}
area : Int -> Int
area i =
    case
        if modBy 3 i == 0 then
            Circle (toFloat i)

        else if modBy 3 i == 1 then
            Rect i (i + 1)

        else
            NoShape
    of
        Circle r ->
            round (r * 2)

        Rect w h ->
            w * h

        NoShape ->
            0


{-| Returns an even `i` itself, and the number of digits of an odd one.
-}
resultMix : Int -> Int
resultMix i =
    case
        if modBy 2 i == 0 then
            Ok i

        else
            Err (String.fromInt i)
    of
        Ok k ->
            k

        Err s ->
            String.length s


{-| Returns `i` when it is above 5, as the length of a string, and otherwise -1.
-}
maybeString : Int -> Int
maybeString i =
    case
        if i > 5 then
            Just (String.repeat i "x")

        else
            Nothing
    of
        Just s ->
            String.length s

        Nothing ->
            -1


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "maybeInt" (maybeInt 30)

                    _ =
                        Debug.log "shape" (List.sum (List.map area (List.range 1 20)))

                    _ =
                        Debug.log "result" (List.sum (List.map resultMix (List.range 1 20)))

                    _ =
                        Debug.log "maybeString" (List.sum (List.map maybeString (List.range 1 10)))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
