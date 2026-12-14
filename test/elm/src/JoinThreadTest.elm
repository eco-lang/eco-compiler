module JoinThreadTest exposing (main)

{-| A value built in the branches of an `if` and matched right after it reads its tag and fields from the branches
(plans/native-perf-gaps-from-jvm-study.md P5.2), so it is never allocated. Covered: `Maybe` with an Int payload and
with a String payload (a boxed field), a three-constructor type (an `scf.index_switch` join, with a field-less
constructor), and a `Result` whose two constructors hold fields of different types at the same index (`Ok Int`,
`Err String`), where no field may be read from the wrong branch.

-}

-- CHECK: maybeInt: 590
-- CHECK: shape: 1148
-- CHECK: result: 125
-- CHECK: maybeString: 35


type Shape
    = Circle Float
    | Rect Int Int
    | NoShape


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
