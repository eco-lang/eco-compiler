module TaskRawPayloadTest exposing (main)

{-| A `Task` holds the Int, Float or Char it succeeds or fails with raw, together with a note of its
kind. If a step lost the kind, a number would be read as a pointer or the reverse. This program runs
`Task.succeed` and `Task.fail` with such payloads through `andThen`, `onError`, `map`, `map2`,
`sequence`, `perform` and `attempt`. Both are also used as function values, in `List.map` and
`Task.onError`. `update` logs each payload that arrives.

The expected output is what Elm gives on node. It is checked without regard to order.

-}

-- CHECK-DAG: attempt-err: 4
-- CHECK-DAG: float: 750
-- CHECK-DAG: int: 6
-- CHECK-DAG: attempt-char-err: 101
-- CHECK-DAG: attempt-ok: 2500
-- CHECK-DAG: attempt-err: 7
-- CHECK-DAG: char: 122
-- CHECK-DAG: float: 1500
-- CHECK-DAG: int: 90
-- CHECK-DAG: int: 5050
-- CHECK-DAG: int: 42
-- CHECK-DAG: char: 113
-- CHECK-DAG: float: 2500
-- CHECK-DAG: int: 42

import Task exposing (Task)


{-| The result of one task, by the type of its payload.

`Int`, `Float` and `Char` carry what a task that cannot fail succeeded with. `Attempt` and
`AttemptChar` carry the result of one that can, with an Int or a Char as its error.

-}
type Msg
    = Int Int
    | Float Float
    | Char Char
    | Attempt (Result Int Float)
    | AttemptChar (Result Char Int)


{-| A task that adds 1 to 100 in a chain of `andThen`s, each step succeeding with the sum so far.
-}
chain : Task Never Int
chain =
    List.foldl (\i t -> t |> Task.andThen (\acc -> Task.succeed (acc + i))) (Task.succeed 0) (List.range 1 100)


main : Program () () Msg
main =
    Platform.worker
        { init =
            \_ ->
                ( ()
                , Cmd.batch
                    [ Task.perform Int (Task.succeed 41 |> Task.map ((+) 1))
                    , Task.perform Float (Task.succeed 1.25 |> Task.andThen (\x -> Task.succeed (x * 2)))
                    , Task.perform Char (Task.succeed 'q')
                    , Task.perform Int (Task.map2 (+) (Task.succeed 20) (Task.succeed 22))
                    , Task.perform Int chain
                    , Task.perform Int (Task.fail 9 |> Task.onError (\e -> Task.succeed (e * 10)))
                    , Task.perform Float (Task.fail 0.5 |> Task.onError (\e -> Task.succeed (e + 1)))
                    , Task.perform Char (Task.fail 'z' |> Task.onError Task.succeed)
                    , Task.attempt Attempt (Task.fail 7)
                    , Task.attempt Attempt (Task.succeed 2.5)
                    , Task.attempt AttemptChar (Task.fail 'e')
                    , Task.perform Int (List.map Task.succeed [ 1, 2, 3 ] |> Task.sequence |> Task.map List.sum)
                    , Task.perform Float (List.map Task.succeed [ 0.5, 0.25 ] |> Task.sequence |> Task.map List.sum)
                    , Task.attempt Attempt (List.map Task.fail [ 4, 5 ] |> Task.sequence |> Task.map (always 0))
                    ]
                )
        , update =
            \msg model ->
                let
                    _ =
                        case msg of
                            Int i ->
                                Debug.log "int" i

                            Float f ->
                                Debug.log "float" (round (f * 1000))

                            Char c ->
                                Debug.log "char" (Char.toCode c)

                            Attempt r ->
                                case r of
                                    Ok f ->
                                        Debug.log "attempt-ok" (round (f * 1000))

                                    Err e ->
                                        Debug.log "attempt-err" e

                            AttemptChar r ->
                                case r of
                                    Ok i ->
                                        Debug.log "attempt-char-ok" i

                                    Err c ->
                                        Debug.log "attempt-char-err" (Char.toCode c)
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
