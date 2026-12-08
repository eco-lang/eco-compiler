module MsgCharCmdMapTest exposing (main)

{-| A Char message mapped to a Float message (plans/primitive-boxing-zero.md §3): the inner command's
messages are Chars, `Cmd.map` turns each into a Float, and both kinds cross the Task manager raw. The
program's message type is `Float`. Nothing is boxed.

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
