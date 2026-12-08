module ProgramIntMsgTest exposing (main)

{-| A program whose message type is `Int` (plans/primitive-boxing-zero.md §3, PLAT_MSG_001): `Task.perform
identity` makes raw Int messages, which the Task manager's continuation and the worker pass to `update`
raw. One command is mapped with `Cmd.map`, which the Task manager carries out as `Task.map` in the messages'
own kinds. Nothing is boxed.

-}

-- BOXES: 0
-- CHECK-DAG: msg: 5
-- CHECK-DAG: msg: 14
-- CHECK: total: 19

import Platform
import Task


main : Program () Int Int
main =
    Platform.worker
        { init =
            \_ ->
                ( 0
                , Cmd.batch
                    [ Task.perform identity (Task.succeed 5)
                    , Cmd.map (\n -> n * 2) (Task.perform identity (Task.succeed 7))
                    ]
                )
        , update =
            \n total ->
                let
                    _ =
                        Debug.log "msg" n

                    next =
                        total + n

                    _ =
                        if next == 19 then
                            Debug.log "total" next

                        else
                            next
                in
                ( next, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
