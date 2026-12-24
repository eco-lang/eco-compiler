module KernelValueCallbackTest exposing (main)

{-| Polymorphic kernels used as function values at Int, Float and Char, with their results read by
compiled code.

Such a kernel takes and returns the values of its type variables boxed, while compiled code expects
a function on Int, Float or Char to use raw ones. `Compiler.PreMono.TypedKernelValues` makes a typed
lambda for the kernel. A closure made without it takes and returns boxed values, and relies on the
runtime to convert them at each call. The results must be the same either way. The kernels are
`Json.Decode.succeed` and `null`, `Task.succeed` and `fail`, and `Debug.todo`, which is only
selected in a branch that is not taken. The `String.foldl` and `foldr` rows are partial applications
whose accumulators are Int, Float and Char. `Debug.log` is a control: another pass gives it its
type.

The expected values are recorded from Elm on node.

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


{-| The Int values the kernels are applied to.
-}
ints : List Int
ints =
    [ 3, 4, 5 ]


{-| The Float values the kernels are applied to.
-}
floats : List Float
floats =
    [ 1.5, 2.25 ]


{-| The Char values the kernels are applied to.
-}
chars : List Char
chars =
    [ 'a', 'b', 'c' ]


{-| Runs `decoder` on the JSON text `null`, which suits `succeed` and `null` decoders.
-}
runAll : D.Decoder a -> Maybe a
runAll decoder =
    D.decodeString decoder "null" |> Result.toMaybe


{-| The results of the four task sequences.

`Recovered` carries the values of the failed tasks, doubled by the error handler.

-}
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
