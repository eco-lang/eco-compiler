module MsgCharCmdMapTest exposing (main)

{-| A Char message that `Cmd.map` turns into a Float message reaches `update` without being boxed.

The inner command's messages are Chars and the program's message type is `Float`. The command
performs a task that gives `'x'`, whose code is 120, and the CHECK lines expect 120 as the message
and as the new model. The `BOXES` line allows no boxed Int, Float or Char in the run.

-}

-- BOXES: 0
-- CHECK: msg: 120
-- CHECK: model: 120

import Platform
import Task


main : Program () Float Float
main =
    Platform.worker
        { init =
            \_ ->
                ( 0
                , Cmd.map (\c -> toFloat (Char.toCode c)) (Task.perform identity (Task.succeed 'x'))
                )
        , update =
            \f model ->
                let
                    _ =
                        Debug.log "msg" f

                    _ =
                        Debug.log "model" (model + f)
                in
                ( model + f, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
