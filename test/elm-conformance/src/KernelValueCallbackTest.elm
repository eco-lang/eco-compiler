module KernelValueCallbackTest exposing (main)

{-| Polymorphic kernels used as function values at Int, Float and Char, with their results read
by compiled code (plans/eco-span-02, G2). Before the typed kernel values pass, such a closure took
or returned its type variable boxed (`Json.Decode.succeed` as a value was
`(!eco.value) -> !eco.value` at Int); the runtime converted at each call. Every closure here must
give the same results under every compiler. `Debug.log` is a control: it was already typed.

Recorded from Elm on node.

-}

-- CHECK: log: 2.25
-- CHECK: log: 1.5
-- CHECK: succeed-ints: [3,4,5]
-- CHECK: null-floats: [1.5,2.25]
-- CHECK: succeed-chars: "abc"
-- CHECK: indexed-succeed: [Just 3,Just 5,Just 7]
-- CHECK: fold-succeed: 12
-- CHECK: map2-null: [Just 2.25,Just 5.0625]
-- CHECK: string-foldl-int: [389,487]
-- CHECK: string-foldr-float: [180.625,122.5]
-- CHECK: string-foldl-char: "oq"
-- CHECK: todo-unused: 14
-- CHECK: debug-log-control: 3.75
-- CHECK-DAG: task-fail-ints: 24
-- CHECK-DAG: task-succeed-chars: 294
-- CHECK-DAG: task-succeed-floats: 15
-- CHECK-DAG: task-succeed-ints: 12

import Array
import Json.Decode as D
import Task


ints : List Int
ints =
    [ 3, 4, 5 ]


floats : List Float
floats =
    [ 1.5, 2.25 ]


chars : List Char
chars =
    [ 'a', 'b', 'c' ]


runAll : D.Decoder a -> Maybe a
runAll decoder =
    D.decodeString decoder "null" |> Result.toMaybe


type Msg
    = GotInts (List Int)
    | GotFloats (List Float)
    | GotChars (List Char)
    | Recovered (List Int)


main : Program () () Msg
main =
    let
        succeedInts =
            List.map D.succeed ints |> List.filterMap runAll

        nullFloats =
            List.map D.null floats |> List.filterMap runAll

        succeedChars =
            Array.map D.succeed (Array.fromList chars) |> Array.toList |> List.filterMap runAll

        indexedSucceed =
            List.indexedMap (\i d -> runAll d |> Maybe.map ((+) i)) (List.map D.succeed ints)

        foldSucceed =
            List.foldl (\d acc -> acc + Maybe.withDefault 0 (runAll d)) 0 (List.map D.succeed ints)

        map2Null =
            List.map2 (\d x -> Maybe.map ((*) x) (runAll d)) (List.map D.null floats) floats

        strFoldInt =
            List.map2 (String.foldl (\c n -> n * 3 + Char.toCode c)) [ 0, 10 ] [ "ab", "cd" ]

        strFoldrFloat =
            List.map2 (String.foldr (\c x -> x / 2 + toFloat (Char.toCode c))) [ 0.5, 1 ] [ "xy", "z" ]

        strFoldChar =
            List.map2 (String.foldl (\c m -> max c m)) [ 'a', 'q' ] [ "hello", "abc" ]

        todoOrSeven =
            if List.isEmpty ints then
                Debug.todo

            else
                \_ -> 7

        todoUnused =
            List.map todoOrSeven [ "x", "y" ]

        logged =
            List.map (Debug.log "log") floats

        _ =
            Debug.log "succeed-ints" succeedInts

        _ =
            Debug.log "null-floats" nullFloats

        _ =
            Debug.log "succeed-chars" (String.fromList succeedChars)

        _ =
            Debug.log "indexed-succeed" indexedSucceed

        _ =
            Debug.log "fold-succeed" foldSucceed

        _ =
            Debug.log "map2-null" map2Null

        _ =
            Debug.log "string-foldl-int" strFoldInt

        _ =
            Debug.log "string-foldr-float" strFoldrFloat

        _ =
            Debug.log "string-foldl-char" (String.fromList strFoldChar)

        _ =
            Debug.log "todo-unused" (List.sum todoUnused)

        _ =
            Debug.log "debug-log-control" (List.sum logged)
    in
    Platform.worker
        { init =
            \_ ->
                ( ()
                , Cmd.batch
                    [ List.map Task.succeed ints |> Task.sequence |> Task.perform GotInts
                    , List.map Task.succeed floats |> Task.sequence |> Task.perform GotFloats
                    , List.map Task.succeed chars |> Task.sequence |> Task.perform GotChars
                    , List.map Task.fail ints
                        |> List.map (Task.onError (\e -> Task.succeed (e * 2)))
                        |> Task.sequence
                        |> Task.perform Recovered
                    ]
                )
        , update =
            \msg model ->
                let
                    _ =
                        case msg of
                            GotInts xs ->
                                Debug.log "task-succeed-ints" (List.sum xs)

                            GotFloats xs ->
                                Debug.log "task-succeed-floats" (round (List.sum xs * 4))

                            GotChars cs ->
                                Debug.log "task-succeed-chars" (List.sum (List.map Char.toCode cs))

                            Recovered xs ->
                                Debug.log "task-fail-ints" (List.sum xs)
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
