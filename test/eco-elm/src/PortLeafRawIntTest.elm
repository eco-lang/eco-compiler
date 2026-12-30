port module PortLeafRawIntTest exposing (main)

{-| An Int payload goes out through a port and comes back without being boxed. The `CHECK-MLIR` line
checks that the compiler calls the variant of `Platform.leaf` made for an Int, and the `BOXES` line
allows no boxed number.

The test harness sends what goes out on `echoOut` back in on `echoIn`. The program sends 7, then 1
and 2 in one `Cmd.batch`, then 9 through `Cmd.map`. The `CHECK` lines have 2 before 1 because a port
delivers the commands of a batch last first.

-}

-- BOXES: 0
-- CHECK: got: 7
-- CHECK: got: 2
-- CHECK: got: 1
-- CHECK: got: 9
-- CHECK: done: 4
-- CHECK-MLIR: <{callee = @Elm_Kernel_Platform_leaf_Int}> : (!eco.value, i64) -> !eco.value

import Platform


{-| Sends an Int to the harness, which returns it on `echoIn`.
-}
port echoOut : Int -> Cmd msg


{-| Receives the Ints sent on `echoOut`.
-}
port echoIn : (Int -> msg) -> Sub msg


{-| An Int that came back.
-}
type Msg
    = Got Int


{-| The number of Ints that have come back.
-}
type alias Model =
    { seen : Int }


main : Program () Model Msg
main =
    Platform.worker
        { init = \_ -> ( { seen = 0 }, echoOut 7 )
        , update = update
        , subscriptions = \m -> if m.seen < 4 then echoIn Got else Sub.none
        }


{-| Logs the Int and sends the next ones: a batch after the first, a mapped command after the third.
-}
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
