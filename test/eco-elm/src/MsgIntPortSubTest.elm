port module MsgIntPortSubTest exposing (main)

{-| An Int that arrives on a port and is itself the message reaches `update` without being boxed.

The program's message type is `Int`, and it subscribes with `echoIn identity`. It sends 3 on
`echoOut` and relies on the host to send the value back on `echoIn`. The model starts at 10, and
the CHECK lines expect 13, 16 and 19, where it stops. The `BOXES` line allows no boxed Int, Float
or Char in the run.

-}

-- BOXES: 0
-- CHECK: model: 13
-- CHECK: model: 16
-- CHECK: model: 19

import Platform


{-| Sends an Int to the host.
-}
port echoOut : Int -> Cmd msg


{-| Subscribes to the Ints that the host sends.
-}
port echoIn : (Int -> msg) -> Sub msg


main : Program () Int Int
main =
    Platform.worker
        { init = \_ -> ( 10, echoOut 3 )
        , update =
            \n model ->
                let
                    next =
                        model + n

                    _ =
                        Debug.log "model" next
                in
                ( next, if next < 19 then echoOut 3 else Cmd.none )
        , subscriptions = \model -> if model < 19 then echoIn identity else Sub.none
        }
