port module PortLeafRawFloatCharTest exposing (main)

{-| A Float payload travels raw through a port (plans/primitive-boxing-elimination.md
step 4): `Elm_Kernel_Platform_leaf_Float`, and back through the incoming
tagger; the program also selects `leaf_Char` for a Char port it never
subscribes to. Nothing is boxed.

-}

-- BOXES: 0
-- CHECK: got: 2.5
-- CHECK-MLIR: <{callee = @Elm_Kernel_Platform_leaf_Float}> : (!eco.value, f64) -> !eco.value
-- CHECK-MLIR: <{callee = @Elm_Kernel_Platform_leaf_Char}> : (!eco.value, i32) -> !eco.value

import Platform


port echoOut : Float -> Cmd msg


port echoIn : (Float -> msg) -> Sub msg


port charOut : Char -> Cmd msg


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
