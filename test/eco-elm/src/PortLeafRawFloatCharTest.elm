port module PortLeafRawFloatCharTest exposing (main)

{-| Float and Char payloads of outgoing ports are given to the runtime as raw numbers, not boxed.
The `CHECK-MLIR` lines check that the compiler calls the variant of `Platform.leaf` made for each
type.

The test harness sends what goes out on `echoOut` back in on `echoIn`, so the Float makes the round
trip and is logged. Nothing comes back for the Char. The `BOXES` line allows no boxed number.

-}

-- BOXES: 0
-- CHECK: got: 2.5
-- CHECK-MLIR: <{callee = @Elm_Kernel_Platform_leaf_Float}> : (!eco.value, f64) -> !eco.value
-- CHECK-MLIR: <{callee = @Elm_Kernel_Platform_leaf_Char}> : (!eco.value, i32) -> !eco.value

import Platform


{-| Sends a Float to the harness, which returns it on `echoIn`.
-}
port echoOut : Float -> Cmd msg


{-| Receives the Float sent on `echoOut`.
-}
port echoIn : (Float -> msg) -> Sub msg


{-| Sends a Char, which nothing in the test receives.
-}
port charOut : Char -> Cmd msg


{-| The Float that came back.
-}
type Msg
    = Got Float


main : Program () { n : Int } Msg
main =
    Platform.worker
        { init = \_ -> ( { n = 0 }, Cmd.batch [ echoOut 2.5, charOut 'z' ] )
        , update =
            \(Got f) m ->
                let
                    _ =
                        Debug.log "got" f
                in
                ( { n = m.n + 1 }, Cmd.none )
        , subscriptions = \m -> if m.n < 1 then echoIn Got else Sub.none
        }
