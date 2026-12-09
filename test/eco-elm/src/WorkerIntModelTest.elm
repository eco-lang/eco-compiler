port module WorkerIntModelTest exposing (main)

{-| A `Platform.worker` whose flags and model are Ints (plans/primitive-boxing-elimination.md
steps 5 and 6a): the flags reach `init` raw, the model is kept as a raw slot
(HEAP_045) and passed to `update` and `subscriptions` raw, and an incoming port's
Int tagger is given its payload raw. Nothing is boxed.

-}

-- BOXES: 0
-- SKIP-AOT: needs `-- FLAGS:` JSON, which only the JIT harness can inject
-- FLAGS: 10
-- CHECK: model: 13
-- CHECK: model: 16
-- CHECK: model: 19

import Platform


port echoOut : Int -> Cmd msg


port echoIn : (Int -> msg) -> Sub msg


{-| A message of a custom type: a primitive message (`Program Int Int Int` with `echoIn identity`) is boxed for
the platform's `sendToApp`, whose contract is an HPointer (REP_BOX_001's listed boxes).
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
