port module WorkerIntModelTest exposing (main)

{-| A `Platform.worker` whose flags and model are both Ints. The native runtime holds the model
between messages, so it must know that the word is a raw Int and not a pointer, and it must pass it
to `update` and `subscriptions` raw.

The flags are 10, and the test host sends each payload of `echoOut` back through `echoIn`. Three
payloads of 3 arrive, and the CHECK lines give the model after each. The `BOXES` line allows no
boxed Int, Float or Char, the flags and the port payloads included.

-}

-- BOXES: 0
-- SKIP-AOT: needs `-- FLAGS:` JSON, which only the JIT harness can inject
-- FLAGS: 10
-- CHECK: model: 13
-- CHECK: model: 16
-- CHECK: model: 19

import Platform


{-| Sends an Int to the host, which sends it back through `echoIn`.
-}
port echoOut : Int -> Cmd msg


{-| Subscribes to the Ints the host sends back.
-}
port echoIn : (Int -> msg) -> Sub msg


{-| The message for a payload that came back through `echoIn`.
-}
type Msg
    = Got Int


main : Program Int Int Msg
main =
    Platform.worker
        { init = \flags -> ( flags, echoOut 3 )
        , update =
            \(Got n) model ->
                let
                    next =
                        model + n

                    _ =
                        Debug.log "model" next
                in
                ( next, if next < 19 then echoOut 3 else Cmd.none )
        , subscriptions = \model -> if model < 19 then echoIn Got else Sub.none
        }
