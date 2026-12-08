port module PortLeafRawIntTest exposing (main)

{-| An Int port payload travels raw from `Platform.leaf` to the harness's echo and
back (plans/primitive-boxing-elimination.md steps 4 and 5): the call selects
`Elm_Kernel_Platform_leaf_Int`, the leaf holds the Int raw, the port manager
delivers it raw, and the incoming tagger is given it raw. A `Cmd.batch` of two
Int commands (delivered last first, PORT_005) and a `Cmd.map` over an Int port
command take the same path. Nothing is boxed; the model is a record.

-}

-- BOXES: 0
-- CHECK: got: 7
-- CHECK: got: 2
-- CHECK: got: 1
-- CHECK: got: 9
-- CHECK: done: 4
-- CHECK-MLIR: <{callee = @Elm_Kernel_Platform_leaf_Int}> : (!eco.value, i64) -> !eco.value

import Platform


port echoOut : Int -> Cmd msg


port echoIn : (Int -> msg) -> Sub msg


type Msg
    = Got Int


type alias Model =
    { seen : Int }


main : Program () Model Msg
main =
    Platform.worker
        { init = \_ -> ( { seen = 0 }, echoOut 7 )
        , update = update
        , subscriptions = \m -> if m.seen < 4 then echoIn Got else Sub.none
        }


update : Msg -> Model -> ( Model, Cmd Msg )
update (Got n) model =
    let
        _ =
            Debug.log "got" n

        seen =
            model.seen + 1

        _ =
            if seen == 4 then
                Debug.log "done" seen

            else
                seen
    in
    ( { seen = seen }
    , if seen == 1 then
        Cmd.batch [ echoOut 1, echoOut 2 ]

      else if seen == 3 then
        Cmd.map identity (echoOut 9)

      else
        Cmd.none
    )
